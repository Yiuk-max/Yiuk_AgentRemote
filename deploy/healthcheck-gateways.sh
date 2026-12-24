#!/usr/bin/env sh
# 多网关健康检查脚本（薄弱点 #11）
# 用法：./deploy/healthcheck-gateways.sh "127.0.0.1:29564 127.0.0.1:29565"
# 返回码：全部存活为 0，任一不可达为 1。
set -eu

TARGETS="${1:-127.0.0.1:29564}"
TIMEOUT="${HEALTHCHECK_TIMEOUT_SEC:-2}"
FAILED=0

for addr in $TARGETS; do
  host="${addr%:*}"
  port="${addr##*:}"
  if command -v nc >/dev/null 2>&1; then
    if nc -z -w "$TIMEOUT" "$host" "$port" >/dev/null 2>&1; then
      echo "OK   $addr"
    else
      echo "FAIL $addr"
      FAILED=1
    fi
  elif timeout "$TIMEOUT" sh -c "</dev/tcp/$host/$port" >/dev/null 2>&1; then
    echo "OK   $addr"
  else
    echo "FAIL $addr"
    FAILED=1
  fi
done

exit "$FAILED"
