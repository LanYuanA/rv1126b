#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
REMOTE="notes-server:/root/work/rv1126b-guide"

echo "[sync] 同步静态教程到 ${REMOTE}/site/（不触碰 data/notes.db）..."
rsync -az --delete \
  --exclude '.git' \
  --exclude 'examples/*.o' \
  "${ROOT_DIR}/dual-cam-tutorial/" "${REMOTE}/site/"

echo "[sync] 同步服务端脚本 server.py..."
rsync -az "${ROOT_DIR}/notes-server/server.py" "${REMOTE}/server.py"

echo "[sync] 同步完成！"
