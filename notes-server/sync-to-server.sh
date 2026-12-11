#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
HOST="notes-server"
REMOTE_DIR="/root/work/rv1126b-guide"

echo "[sync] 打包并同步静态教程到 ${HOST}:${REMOTE_DIR}/site/（不触碰 data/notes.db）..."
tar -C "${ROOT_DIR}/dual-cam-tutorial" \
  --exclude='.git' \
  --exclude='examples/build' \
  --exclude='examples/*.o' \
  -czf - . \
| ssh -o ConnectTimeout=15 "${HOST}" "set -e; mkdir -p ${REMOTE_DIR}/site_new; tar -xzf - -C ${REMOTE_DIR}/site_new; rm -rf ${REMOTE_DIR}/site_old; [ -d ${REMOTE_DIR}/site ] && mv ${REMOTE_DIR}/site ${REMOTE_DIR}/site_old; mv ${REMOTE_DIR}/site_new ${REMOTE_DIR}/site; rm -rf ${REMOTE_DIR}/site_old; ls -1 ${REMOTE_DIR}/site/chapters | wc -l"

echo "[sync] 同步完成！"
