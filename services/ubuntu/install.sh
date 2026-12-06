#!/usr/bin/env bash
# P5PSP Dedicated Ubuntu Server 1-Command Installer
# Target: Ubuntu Server 22.04 / 24.04 (8-core / 8 GB RAM / 246 GB storage)
# Installs: Docker Engine + Compose v2, UFW Firewall, Log Rotation, Systemd 24/7 Auto-Start,
#           Caddy HTTPS Reverse Proxy + P5PSP Website + Ad-Hoc Relay (27312 TCP/UDP) + Discord Bot.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
ENV_FILE="${REPO_ROOT}/services/.env"
ENV_EXAMPLE="${REPO_ROOT}/services/.env.example"
COMPOSE_FILE="${SCRIPT_DIR}/docker-compose.prod.yml"
SERVICE_TEMPLATE="${SCRIPT_DIR}/p5psp-server.service"
SERVICE_DEST="/etc/systemd/system/p5psp-server.service"

DRY_RUN=0
SKIP_UFW=0
SKIP_SYSTEMD=0
SKIP_START=0

for arg in "$@"; do
  case "$arg" in
    --dry-run)      DRY_RUN=1 ;;
    --skip-ufw)     SKIP_UFW=1 ;;
    --skip-systemd) SKIP_SYSTEMD=1 ;;
    --skip-start)   SKIP_START=1 ;;
    -h|--help)
      echo "Usage: sudo bash services/ubuntu/install.sh [--dry-run] [--skip-ufw] [--skip-systemd] [--skip-start]"
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 1
      ;;
  esac
done

log()  { printf "\033[1;36m[p5psp-ubuntu]\033[0m %s\n" "$*"; }
warn() { printf "\033[1;33m[p5psp-ubuntu]\033[0m %s\n" "$*"; }
err()  { printf "\033[1;31m[p5psp-ubuntu]\033[0m %s\n" "$*" >&2; }

if [[ "${DRY_RUN}" -eq 0 && "${EUID}" -ne 0 ]]; then
  err "Please run as root: sudo bash services/ubuntu/install.sh"
  exit 1
fi

log "Repository root: ${REPO_ROOT}"

# 1. Verify OS & Resources
if [[ -f /etc/os-release ]]; then
  # shellcheck disable=SC1091
  source /etc/os-release
  log "Detected OS: ${PRETTY_NAME:-Linux} ($(uname -m))"
fi
CORES="$(nproc 2>/dev/null || echo 1)"
RAM_MB="$(awk '/MemTotal/ {printf "%d", $2/1024}' /proc/meminfo 2>/dev/null || echo 0)"
DISK_GB="$(df -BG "${REPO_ROOT}" 2>/dev/null | awk 'NR==2 {gsub("G",""); print $4}' || echo 0)"
log "Host resources: ${CORES} CPU cores, ${RAM_MB} MiB RAM, ${DISK_GB} GiB free disk"

# 2. Install base packages + Docker Engine & Compose plugin if missing
install_docker() {
  if command -v docker >/dev/null 2>&1 && docker compose version >/dev/null 2>&1; then
    log "Docker & Compose plugin already installed: $(docker --version)"
    return 0
  fi
  if [[ "${DRY_RUN}" -eq 1 ]]; then
    log "[dry-run] Would install docker.io / official Docker Engine + docker-compose-plugin + ufw + curl"
    return 0
  fi
  log "Installing Docker Engine, Compose v2, UFW, curl, openssl..."
  export DEBIAN_FRONTEND=noninteractive
  apt-get update -qq
  apt-get install -y -qq ca-certificates curl gnupg lsb-release openssl ufw jq

  if apt-cache show docker.io >/dev/null 2>&1 && apt-cache show docker-compose-v2 >/dev/null 2>&1; then
    apt-get install -y -qq docker.io docker-compose-v2
    apt-get install -y -qq docker-buildx 2>/dev/null || true
  else
    install -m 0755 -d /etc/apt/keyrings
    if [[ ! -f /etc/apt/keyrings/docker.gpg ]]; then
      curl -fsSL https://download.docker.com/linux/ubuntu/gpg | gpg --dearmor -o /etc/apt/keyrings/docker.gpg
      chmod a+r /etc/apt/keyrings/docker.gpg
    fi
    ARCH="$(dpkg --print-architecture)"
    CODENAME="$(. /etc/os-release && echo "${VERSION_CODENAME}")"
    echo "deb [arch=${ARCH} signed-by=/etc/apt/keyrings/docker.gpg] https://download.docker.com/linux/ubuntu ${CODENAME} stable" \
      > /etc/apt/sources.list.d/docker.list
    apt-get update -qq
    apt-get install -y -qq docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin
  fi
  systemctl enable --now docker
}

install_docker

# 3. Configure Docker log rotation to protect the 246 GB SSD long-term
configure_logging() {
  if [[ "${DRY_RUN}" -eq 1 ]]; then
    log "[dry-run] Would configure /etc/docker/daemon.json json-file log rotation"
    return 0
  fi
  mkdir -p /etc/docker
  if [[ ! -f /etc/docker/daemon.json ]]; then
    cat > /etc/docker/daemon.json <<'EOF'
{
  "log-driver": "json-file",
  "log-opts": {
    "max-size": "25m",
    "max-file": "5"
  }
}
EOF
    systemctl reload docker 2>/dev/null || systemctl restart docker 2>/dev/null || true
    log "Configured Docker global log rotation (max 25 MB x 5 files/container)"
  fi
}

configure_logging

# 4. Bootstrap services/.env (never overwrites existing secrets)
bootstrap_env() {
  mkdir -p "${REPO_ROOT}/services/data" "${REPO_ROOT}/dist"
  if [[ ! -f "${ENV_FILE}" ]]; then
    if [[ "${DRY_RUN}" -eq 1 ]]; then
      log "[dry-run] Would create ${ENV_FILE} from ${ENV_EXAMPLE} with auto-generated HUB_API_SECRET"
      return 0
    fi
    cp "${ENV_EXAMPLE}" "${ENV_FILE}"
    SECRET="$(openssl rand -hex 32)"
    sed -i "s|^HUB_API_SECRET=.*|HUB_API_SECRET=${SECRET}|" "${ENV_FILE}"
    chmod 600 "${ENV_FILE}"
    warn "Created ${ENV_FILE} with a fresh HUB_API_SECRET."
    warn "Edit ${ENV_FILE} to add your DISCORD_TOKEN, DISCORD_CLIENT_ID, DISCORD_GUILD_ID, and optional SITE_DOMAIN."
  else
    log "Keeping existing ${ENV_FILE}"
  fi
}

bootstrap_env

# 5. Configure UFW Firewall (SSH + HTTP/HTTPS + P5PSP Ad-Hoc 27312 TCP/UDP)
configure_ufw() {
  if [[ "${SKIP_UFW}" -eq 1 ]]; then
    log "Skipping UFW firewall configuration (--skip-ufw)"
    return 0
  fi
  if [[ "${DRY_RUN}" -eq 1 ]]; then
    log "[dry-run] Would configure UFW: allow 22/tcp, 80/tcp, 443/tcp, 443/udp, 27312/tcp, 27312/udp"
    return 0
  fi
  if ! command -v ufw >/dev/null 2>&1; then
    warn "ufw not installed; skipping firewall rules"
    return 0
  fi
  log "Configuring UFW firewall rules..."
  ufw default deny incoming >/dev/null
  ufw default allow outgoing >/dev/null
  ufw allow 22/tcp comment "SSH" >/dev/null
  ufw allow 80/tcp comment "P5PSP Caddy HTTP" >/dev/null
  ufw allow 443/tcp comment "P5PSP Caddy HTTPS" >/dev/null
  ufw allow 443/udp comment "P5PSP Caddy HTTP3" >/dev/null
  ufw allow 27312/tcp comment "P5PSP Ad-Hoc Hub TCP" >/dev/null
  ufw allow 27312/udp comment "P5PSP Ad-Hoc Hub UDP" >/dev/null
  ufw --force enable >/dev/null
  log "UFW enabled: allowed 22/tcp, 80/tcp, 443/tcp+udp, 27312/tcp+udp"
}

configure_ufw

# 6. Install systemd service for automatic 24/7 boot startup
install_systemd() {
  if [[ "${SKIP_SYSTEMD}" -eq 1 ]]; then
    log "Skipping systemd service installation (--skip-systemd)"
    return 0
  fi
  if [[ "${DRY_RUN}" -eq 1 ]]; then
    log "[dry-run] Would render ${SERVICE_TEMPLATE} -> ${SERVICE_DEST} and enable p5psp-server.service"
    return 0
  fi
  sed "s|__INSTALL_DIR__|${REPO_ROOT}|g" "${SERVICE_TEMPLATE}" > "${SERVICE_DEST}"
  chmod 644 "${SERVICE_DEST}"
  systemctl daemon-reload
  systemctl enable p5psp-server.service
  log "Enabled systemd auto-start: p5psp-server.service"
}

install_systemd

# 7. Validate Compose config & launch stack
if [[ "${DRY_RUN}" -eq 1 ]]; then
  log "[dry-run] Validation complete! Ready to deploy on Ubuntu Server."
  exit 0
fi

if [[ "${SKIP_START}" -eq 1 ]]; then
  log "Skipping stack start (--skip-start)."
  exit 0
fi

log "Building and starting P5PSP production stack (Caddy + Hub + Website + Discord Bot)..."
docker compose --env-file "${ENV_FILE}" -f "${COMPOSE_FILE}" up -d --build --remove-orphans

# 8. Live health check
log "Waiting for Hub Server & Caddy reverse proxy..."
for i in $(seq 1 20); do
  if curl -fsS http://127.0.0.1:8080/api/status >/dev/null 2>&1; then
    break
  fi
  sleep 1
done

STATUS_JSON="$(curl -fsS http://127.0.0.1:8080/api/status || true)"
if [[ -n "${STATUS_JSON}" ]]; then
  log "Hub Server healthy: ${STATUS_JSON}"
else
  warn "Hub Server did not respond on 127.0.0.1:8080 yet; inspect with: docker compose -f ${COMPOSE_FILE} logs"
fi

LAN_IP="$(hostname -I 2>/dev/null | awk '{print $1}')"
log "=================================================================="
log " P5PSP Ubuntu Backend Server is LIVE!"
log "   Website / API : http://${LAN_IP:-localhost}/"
log "   PS5 Ad-Hoc Hub: ${LAN_IP:-localhost}:27312 (TCP + UDP)"
log "   Manage service: sudo systemctl {status|restart|stop} p5psp-server"
log "   Live logs     : docker compose -f ${COMPOSE_FILE} logs -f"
log "=================================================================="
