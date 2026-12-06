FROM node:22-alpine
WORKDIR /app
COPY package.json ./
COPY src ./src
ENV PORT=8080
ENV HUB_PORT=27312
ENV WEBSITE_DIR=/website
ENV DATA_DIR=/data
RUN mkdir -p /data
EXPOSE 8080/tcp 27312/tcp 27312/udp
CMD ["node", "src/server.js"]
