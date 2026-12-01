#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
TEMP_CERT_DIR=$(mktemp -d)
cleanup(){ kill "${PID:-0}" 2>/dev/null || true; wait "${PID:-0}" 2>/dev/null || true; rm -rf "$TEMP_CERT_DIR"; }
trap cleanup EXIT
openssl req -x509 -newkey rsa:2048 -sha256 -nodes -days 1 \
  -keyout "$TEMP_CERT_DIR/key.pem" -out "$TEMP_CERT_DIR/cert.pem" \
  -subj '/CN=localhost' -addext 'subjectAltName=DNS:localhost,IP:127.0.0.1' >/dev/null 2>&1
export CS375_TLS_CERT="$TEMP_CERT_DIR/cert.pem" CS375_TLS_KEY="$TEMP_CERT_DIR/key.pem"
export CS375_DEMO_PASSWORD='local-test-only-password'
./build/secure_rpc_server >"$TEMP_CERT_DIR/server.log" 2>&1 & PID=$!
sleep 0.3
OUT=$(printf 'groups\nlogin alice local-test-only-password\ncreate CS375\njoin 1\nsend hello\nleave\nsend denied\nexit\n' | ./build/secure_rpc_client)
printf '%s\n' "$OUT"
for EXPECT in 'ERROR: Invalid session token' 'OK: Authenticated' 'OK: Created group 1' 'OK: Joined group 1' 'OK: Message stored in group 1' 'ERROR: Write permission denied'; do
  grep -Fq "$EXPECT" <<<"$OUT" || { echo "FAILED: $EXPECT"; exit 1; }
done
echo 'PASS: TLS, login, auth, group actions, ACL denial'
