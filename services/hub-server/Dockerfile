FROM node:22-alpine
WORKDIR /app
COPY services/hub-server/package.json ./
COPY services/hub-server/src ./src
COPY services/website ./website
ENV PORT=8080
ENV HUB_PORT=27312
ENV WEBSITE_DIR=/app/website
ENV DATA_DIR=/app/data
RUN mkdir -p /app/data
EXPOSE 8080/tcp 27312/tcp 27312/udp
CMD ["node", "src/server.js"]
