#!/usr/bin/env bash
# A game kept as a folder is on the console once all of it is, against
# tests/mock_romm.py: one a download left halfway can be downloaded again.
#   make host && tests/folders_e2e.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"
MOCK_PORT=8885 WEB_PORT=8775
API="http://127.0.0.1:${WEB_PORT}" MOCK="http://127.0.0.1:${MOCK_PORT}"
trap 'kill $(jobs -p) 2>/dev/null || true; [[ -n "${KEEP_T:-}" ]] || rm -rf "$T"' EXIT

fail() { echo "FAIL: $*"; echo "--- daemon log"; tail -60 "$T/daemon.log"; find "$G"; exit 1; }
post() { curl -sf -X POST "$API$1" -d "${2:-{\}}"; }
admin() { curl -sf -X POST "$MOCK/_admin/$1" -d "$2" >/dev/null; }
count() { curl -sf "$API/api/status" | python3 -c "import json,sys; s=json.load(sys.stdin)['sync']; print(s['sync_count'] if not s['running'] else -1)"; }
wait_sync() { for _ in $(seq 1 60); do [[ "$(count)" -ge "$1" ]] && return 0; sleep 0.25; done; fail "sync #$1 did not finish"; }
syncnow() { local n; n=$(count); while [[ "$n" == -1 ]]; do sleep 0.25; n=$(count); done; post /api/sync >/dev/null; wait_sync $((n + 1)); }
here() { # as the library, the game's own page and the console's list have it
  curl -sf "$API/api/roms?platform_id=74&limit=60" | python3 -c "import json,sys; print([g['installed'] for g in json.load(sys.stdin)['items'] if g['id']==$1][0], end='/')"
  curl -sf "$API/api/roms/$1/on_console" | python3 -c "import json,sys; print(json.load(sys.stdin)['installed'], end='/')"
  curl -sf "$API/api/installed" | python3 -c "import json,sys; print($1 in [g['id'] for g in json.load(sys.stdin)])"; }
YES=True/True/True NO=False/False/False
ended() { # the newest download of the game, once it's no longer busy
  local r
  for _ in $(seq 1 80); do
    r="$(curl -sf "$API/api/downloads" | python3 -c "
import json,sys
d=json.load(sys.stdin); d=d if isinstance(d,list) else next(v for v in d.values() if isinstance(v,list))
print(max((x['id'],x['status']) for x in d if x['rom_id']==$1)[1])")"
    case "$r" in done|error|cancelled) echo "$r"; return 0;; esac
    sleep 0.25
  done
  echo "never ended: $r"
}
start() {
  ROMM_SYNC_DATA="$T/data" ROMM_SYNC_HOMEBREW="$T/homebrew" ROMM_SYNC_APP_DIRS="$T/apps" ROMM_SYNC_FS_ROOTS="$T" \
    "$ROOT/build/host/romm-sync" >>"$T/daemon.log" 2>&1 &
  PID=$!
  for _ in $(seq 1 40); do curl -sf "$API/api/status" >/dev/null && return 0; sleep 0.25; done
  fail "didn't start"
}
game() { # $1: id, $2: name; three files, the biggest last
  admin rom "$(python3 -c "import json; print(json.dumps({'id':$1,'platform_id':74,'name':'$2','fs_name':'$2','files':[
    {'id':${1}1,'file_name':'one.bin','sub':'','content':'one'},
    {'id':${1}2,'file_name':'two.bin','sub':'data','content':'two two'},
    {'id':${1}3,'file_name':'big.bin','sub':'','content':'the biggest of them'}]}))")"
}

G="$T/games/PS5"
mkdir -p "$T/data" "$T/homebrew" "$G"
python3 - "$ROOT/platform/ps5/emulators.json" "$T" "$WEB_PORT" <<'PY'
import json, sys
src, root, port = sys.argv[1:4]
p = [e for e in json.load(open(src))["emulators"] if e["id"] == "ps-games"][0]["profile"]
p.update(root=root, ps_users=root + "/home", image_mounts=root + "/mnt", manual_list=root + "/manual.lst")
json.dump({"web_port": int(port), "sync_interval_min": 0, "profiles_custom": True,
           "profiles": [dict(p, id="ps-games", name="PS4 and PS5 games", enabled=True)]}, open(root + "/data/config.json", "w"))
PY
python3 "$ROOT/tests/mock_romm.py" $MOCK_PORT 2>"$T/mock.log" &
for _ in $(seq 1 40); do curl -sf "$MOCK/api/heartbeat" >/dev/null && break; sleep 0.25; done
admin platform '{"id":74,"slug":"ps5","name":"PlayStation 5"}'
game 760 Left; game 761 Whole; game 762 Mine; game 763 Newer; game 764 Fresh

put() { mkdir -p "$G/$1/data"; printf one > "$G/$1/one.bin"; printf 'two two' > "$G/$1/data/two.bin"; }
put Left                                                       # an older version's download stopped here
put Whole; printf 'the biggest of them' > "$G/Whole/big.bin"
put Mine; echo patched > "$G/Mine/patch.bin"                   # the user's own, not RomM's files
put Newer; rm "$G/Newer/data/two.bin"; printf 'the biggest of them' > "$G/Newer/big.bin" # RomM got a small file since
start
post /api/pair/start "{\"server_url\":\"$MOCK\"}" >/dev/null
for _ in $(seq 1 20); do curl -sf "$API/api/status" | grep -q '"paired": *true' && break; sleep 0.5; done
post /api/setup/finish '{"conflict_policy":"ask"}' >/dev/null
wait_sync 1; syncnow

echo "1. a folder with its biggest file missing isn't on the console; whole ones, the user's own and one RomM added to are"
[[ "$(here 760)" == "$NO" ]] || fail "left halfway: $(here 760)"
[[ "$(here 761)" == "$YES" && "$(here 762)" == "$YES" && "$(here 763)" == "$YES" ]] || fail "the others: $(here 761) $(here 762) $(here 763)"
echo "2. downloaded again, it's there, and only what was missing came"
: > "$T/mock.log"
post /api/download '{"rom_id":760,"name":"Left"}' >/dev/null; [[ "$(ended 760)" == done ]] || fail "downloading the rest: $(ended 760)"
[[ "$(cat "$G/Left/big.bin")" == "the biggest of them" && "$(here 760)" == "$YES" ]] || fail "after the rest came: $(here 760)"
grep -q "7603/files/content" "$T/mock.log" && ! grep -q "760[12]/files/content" "$T/mock.log" || fail "asked for: $(grep content "$T/mock.log")"

echo "3. a download that stops leaves the game off the console, over a sync and a restart, until the rest is in"
f="$(python3 -c "import json; print(json.dumps({'id':764,'platform_id':74,'name':'Fresh','fs_name':'Fresh','files':[
  {'id':7641,'file_name':'big.bin','sub':'','content':'the biggest of them'},
  {'id':7642,'file_name':'small.bin','sub':'','content':'small','gone':1}]}))")"
admin rom "$f"
post /api/download '{"rom_id":764,"name":"Fresh"}' >/dev/null; [[ "$(ended 764)" == error ]] || fail "one file gone: $(ended 764)"
syncnow
[[ -f "$G/Fresh/big.bin" && "$(here 764)" == "$NO" ]] || fail "stopped, only a small file missing: $(here 764)"
kill "$PID"; wait "$PID" 2>/dev/null || true; start; sleep 2; syncnow
[[ "$(here 764)" == "$NO" ]] || fail "after a restart: $(here 764)"
admin rom "${f/, \"gone\": 1/}"
post /api/download '{"rom_id":764,"name":"Fresh"}' >/dev/null; [[ "$(ended 764)" == done && "$(here 764)" == "$YES" ]] || fail "the rest: $(ended 764) $(here 764)"

echo "4. a file put there by hand completes one too; the folders that are whole aren't asked about again"
rm "$G/Left/big.bin"; python3 - "$T/data/state.json" <<'PY'
import json, sys
s = json.load(open(sys.argv[1])); [e.pop("whole", None) for p, e in s["roms"].items() if p.endswith("/Left")]
json.dump(s, open(sys.argv[1] + ".new", "w"))
PY
kill "$PID"; wait "$PID" 2>/dev/null || true; mv "$T/data/state.json.new" "$T/data/state.json"; start; sleep 2; syncnow
[[ "$(here 760)" == "$NO" ]] || fail "missing again: $(here 760)"
printf 'the biggest of them' > "$G/Left/big.bin"; syncnow
[[ "$(here 760)" == "$YES" ]] || fail "put there by hand: $(here 760)"
: > "$T/mock.log"; syncnow
! grep -qE "GET /api/roms/76[0-9] " "$T/mock.log" || fail "asked again: $(grep "/api/roms/76" "$T/mock.log")"
echo OK
