#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
HOST="notes-server"
REMOTE_DIR="/root/work/rv1126b-guide"
TAR_TMP="/tmp/rv1126b-site-sync.tar.gz"

echo "[sync] 打包静态教程（剔除构建产物，不触碰远端 data/notes.db）..."
tar -C "${ROOT_DIR}/dual-cam-tutorial" \
  --exclude='.git' \
  --exclude='examples/build' \
  --exclude='examples/*/*.o' \
  --exclude='examples/*/*.ko' \
  --exclude='examples/*/*.mod*' \
  --exclude='examples/*/.*.cmd' \
  --exclude='examples/*/Module.symvers' \
  --exclude='examples/*/modules.order' \
  -czf "${TAR_TMP}" .

echo "[sync] 通过限速 scp 上传至 ${HOST}（规避 WSL2 TCP MTU 卡顿）..."
scp -o ConnectTimeout=15 -l 400 "${TAR_TMP}" "${HOST}:/tmp/rv1126b-site-sync.tar.gz"
rm -f "${TAR_TMP}"

echo "[sync] 原子替换 ${REMOTE_DIR}/site/..."
ssh -o ConnectTimeout=15 "${HOST}" "set -e; mkdir -p ${REMOTE_DIR}/site_new; tar -xzf /tmp/rv1126b-site-sync.tar.gz -C ${REMOTE_DIR}/site_new; rm -rf ${REMOTE_DIR}/site_old; [ -d ${REMOTE_DIR}/site ] && mv ${REMOTE_DIR}/site ${REMOTE_DIR}/site_old; mv ${REMOTE_DIR}/site_new ${REMOTE_DIR}/site; rm -rf ${REMOTE_DIR}/site_old /tmp/rv1126b-site-sync.tar.gz; echo \"[sync] 远端章节数: \$(ls -1 ${REMOTE_DIR}/site/chapters | wc -l)\""

echo "[sync] 同步完成！"
