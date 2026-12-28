#!/usr/bin/env bash
# A drive that fills up during a download, against tests/mock_romm.py: a game
# that can't fit isn't started, one that may not gets a warning, and what came
# of one the drive had no room for stays, over a restart too, to carry on from.
#   make host && tests/diskfull_e2e.sh
# Needs a drive of 96 MB: an empty one mounted at $SMALL_DISK, else a tmpfs made with sudo.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"
MOCK_PORT=8886 WEB_PORT=8776
API="http://127.0.0.1:${WEB_PORT}" MOCK="http://127.0.0.1:${MOCK_PORT}"
D="${SMALL_DISK:-$T/disk}" MOUNTED=
cleanup() {
  kill $(jobs -p) 2>/dev/null || true
  wait 2>/dev/null || true
  [[ -z "$MOUNTED" ]] || sudo -n umount "$D" || return 0
  [[ -n "${KEEP_T:-}" ]] || rm -rf "$T"
}
trap cleanup EXIT

fail() { echo "FAIL: $*"; echo "--- daemon log"; tail -60 "$T/daemon.log"; ls -la "$D/games/PS5" || true; exit 1; }
post() { curl -sf -X POST "$API$1" -d "${2:-{\}}"; }
admin() { curl -sf -X POST "$MOCK/_admin/$1" -d "$2" >/dev/null; }
rows() { curl -sf "$API/api/downloads" | python3 -c "
import json,sys
d=json.load(sys.stdin); d=d if isinstance(d,list) else d.get('jobs', d.get('items', d.get('downloads')))
for x in d:
    if x['rom_id']==$1: print('%s|%s|%s' % (x['status'], x['id'], x['error']))"; }
ended() { # the game's row once it's no longer busy
  local r
  for _ in $(seq 1 120); do
    r="$(rows "$1")"
    case "$r" in done*|error*|cancelled*) echo "$r"; return 0;; esac
    sleep 0.25
  done
  echo "never ended: $r"
}
start() { # $1: connections
  ROMM_SYNC_PARALLEL="$1" ROMM_SYNC_DATA="$T/data" ROMM_SYNC_HOMEBREW="$T/homebrew" ROMM_SYNC_APP_DIRS="$T/apps" \
    ROMM_SYNC_FS_ROOTS="$T" "$ROOT/build/host/romm-sync" >>"$T/daemon.log" 2>&1 &
  PID=$!
  for _ in $(seq 1 40); do curl -sf "$API/api/status" >/dev/null && return 0; sleep 0.25; done
  fail "didn't start"
}
stop() { kill "$PID"; wait "$PID" 2>/dev/null || true; }
get() { # asked again while the games here are still being matched to RomM's
  for _ in $(seq 1 40); do
    [[ "$(curl -s -o "$T/out" -w '%{http_code}' -X POST "$API/api/download" -d "{\"rom_id\":$1,\"name\":\"g$1\"}")" == 200 ]] && return 0
    sleep 0.25
  done
  fail "asked for $1: $(cat "$T/out")"
}

mkdir -p "$T/data" "$T/homebrew" "$D"
if [[ -z "${SMALL_DISK:-}" ]]; then sudo -n mount -t tmpfs -o size=96m,mode=0777 none "$D"; MOUNTED=1; fi
python3 - "$ROOT/platform/ps5/emulators.json" "$T" "$D" "$WEB_PORT" <<'PY'
import base64, json, os, sys
src, root, disk, port = sys.argv[1:5]
p = [e for e in json.load(open(src))["emulators"] if e["id"] == "ps-games"][0]["profile"]
p.update(root=disk, ps_users=root + "/home", image_mounts=root + "/mnt", manual_list=root + "/manual.lst")
nx = {"id": "nx", "name": "Switch", "enabled": True, "root": disk, "rom_dir": "{root}/switch",
      "platforms": [{"romm": ["switch"], "dir": "switch", "emulator": "nxlike"}]}
json.dump({"web_port": int(port), "sync_interval_min": 0, "profiles_custom": True,
           "profiles": [dict(p, id="ps-games", name="PS4 and PS5 games", enabled=True), nx]}, open(root + "/data/config.json", "w"))
for i in (741, 742):
    big = os.urandom(60 * 1000 * 1000)
    open("%s/%d" % (root, i), "wb").write(big)
    json.dump({"id": i, "platform_id": 74, "name": "Big %d" % i, "fs_name": "Big %d.ffpkg" % i,
               "files": [{"id": i * 10, "file_name": "Big %d.ffpkg" % i, "sub": "", "content_b64": base64.b64encode(big).decode()}]},
              open("%s/%d.json" % (root, i), "w"))
parts = [os.urandom(30 * 1000 * 1000) for _ in range(2)]
for n, b in enumerate(parts):
    open("%s/part%d" % (root, n), "wb").write(b)
b64 = [base64.b64encode(b).decode() for b in parts]
json.dump({"id": 743, "platform_id": 74, "name": "Folder", "fs_name": "Folder", "files": [
    {"id": 7431, "file_name": "a.bin", "sub": "", "content_b64": b64[0]},
    {"id": 7432, "file_name": "b.bin", "sub": "data", "content_b64": b64[1]}]}, open(root + "/743.json", "w"))
name = "Base [0100AAAA00000000][v0].nsp"
json.dump({"id": 751, "platform_id": 75, "name": "Base", "fs_name": name,
           "files": [{"id": 7511, "file_name": name, "sub": "", "content_b64": b64[0]}]}, open(root + "/751.json", "w"))
name = "Base Update [0100AAAA00000800][v65536].nsp"
json.dump({"id": 752, "platform_id": 75, "name": "Base Update", "fs_name": name,
           "files": [{"id": 7521, "file_name": name, "sub": "", "content_b64": b64[1]}]}, open(root + "/752.json", "w"))
PY
python3 "$ROOT/tests/mock_romm.py" $MOCK_PORT 2>"$T/mock.log" &
for _ in $(seq 1 40); do curl -sf "$MOCK/api/heartbeat" >/dev/null && break; sleep 0.25; done
admin platform '{"id":74,"slug":"ps5","name":"PlayStation 5"}'
admin platform '{"id":75,"slug":"switch","name":"Nintendo Switch"}'
for i in 741 742 743 751 752; do admin rom "@$T/$i.json"; done
start 1
post /api/pair/start "{\"server_url\":\"$MOCK\"}" >/dev/null
for _ in $(seq 1 20); do curl -sf "$API/api/status" | grep -q '"paired": *true' && break; sleep 0.5; done
post /api/setup/finish '{"conflict_policy":"ask"}' >/dev/null

try() { # $1: the game, $2: connections
  local f="$D/games/PS5/Big $1.ffpkg" r id came
  rm -f "$T/data/room" "$D/games/PS5/"*.ffpkg
  head -c 56000000 /dev/zero > "$D/filler"
  echo "$2 connection(s): a game that can't fit isn't started"
  get "$1"; r="$(ended "$1")"
  [[ "$r" == "error|"*"not enough room: it needs 60 MB, and the drive has "*" MB left" && ! -e "$f.part" ]] || fail "too big: $r"

  echo "$2 connection(s): one that may not fit starts with a warning; a drive that's full after all says so"
  echo "100000000 200000000" > "$T/data/room"
  id="$(cut -d'|' -f2 <<< "$r")"
  for _ in $(seq 1 8); do # over several connections the start may not be in yet when it fills up: nothing to keep then
    post /api/downloads/retry "{\"id\":$id}" >/dev/null; r="$(ended "$1")"
    [[ "$r" == *"the drive is full"* && ! -e "$f.part" ]] || break
    [[ "$r" != *"carries on"* ]] || fail "nothing kept, yet it says so: $r"
  done
  [[ "$r" == "error|"*"the drive is full"*"carries on where it stopped"* ]] || fail "full: $r"
  grep -q "Big $1: 60 MB to come, and the drive says it has 100 MB left: it may not fit" "$T/daemon.log" || fail "no warning"
  grep -q "the drive took no more of .*Big $1.ffpkg after [1-9][0-9]* bytes (errno 28); it says 100000000 are left, 200000000 unused" "$T/daemon.log" || fail "the numbers aren't in the log"
  came="$(stat -c %s "$f.part")"
  (( came > 0 && came < 60000000 )) && cmp -n "$came" "$f.part" "$T/$1" || fail "what came must stay, whole from its start: $came"

  echo "$2 connection(s): it's still there after a restart, and carries on once there's room"
  stop; start "$2"
  r="$(rows "$1")"
  [[ "$r" == "error|"*"the drive is full"* && "$(stat -c %s "$f.part")" == "$came" ]] || fail "after a restart: $r"
  rm "$D/filler"
  : > "$T/mock.log"
  post /api/downloads/retry "{\"id\":$(cut -d'|' -f2 <<< "$r")}" >/dev/null; r="$(ended "$1")"
  [[ "$r" == "done|"* ]] && cmp "$f" "$T/$1" && [[ ! -e "$f.part" ]] || fail "carried on: $r"
  python3 -c "import json; assert not json.load(open('$T/data/state.json')).get('unfinished')" || fail "still listed as unfinished"
}
try 741 1
stop; start 4
try 742 4

echo "clearing the list removes what came; so does a restart, of a download nothing kept"
stop; start 1
rm -f "$D/games/PS5/"*.ffpkg; head -c 56000000 /dev/zero > "$D/filler"
get 741; r="$(ended 741)"
[[ "$r" == "error|"*"the drive is full"* && -s "$D/games/PS5/Big 741.ffpkg.part" ]] || fail "full again: $r"
post /api/downloads/clear >/dev/null
[[ ! -e "$D/games/PS5/Big 741.ffpkg.part" ]] || fail "cleared, but its file stayed"
echo stray > "$D/games/PS5/Stray.ffpkg.part"
stop; start 1
[[ ! -e "$D/games/PS5/Stray.ffpkg.part" && -z "$(rows 741)" ]] || fail "a stray one must go: $(rows 741)"

# A game of several files: what's whole stays, and so does the one it stopped at.
several() { # $1: the game, $2: its folder, $3 and $4: what its two files end as
  local r had
  stop; start 1
  rm -f "$T/data/room"; echo "100000000 200000000" > "$T/data/room"
  head -c 56000000 /dev/zero > "$D/filler"
  get "$1"; r="$(ended "$1")"
  [[ "$r" == "error|"*"the drive is full"* ]] || fail "$2: $r"
  ls "$D/$2" >/dev/null 2>&1 || fail "$2: not there: $(find "$D" -type f)"
  had="$(find "$D/$2" -name '*.part')"
  [[ "$(wc -l <<< "$had")" == 1 && -s "$had" ]] || fail "$2: the unfinished one must stay: $(find "$D/$2" -type f)"
  stop; start 1
  [[ -s "$had" ]] || fail "$2: gone after a restart"
  rm "$D/filler"
  post /api/downloads/retry "{\"id\":$(rows "$1" | cut -d'|' -f2)}" >/dev/null; r="$(ended "$1")"
  [[ "$r" == "done|"* && ! -e "$had" ]] && cmp "$D/$2/$3" "$T/part0" && cmp "$D/$2/$4" "$T/part1" \
    || fail "$2, carried on: $r $(find "$D/$2" -type f)"
  rm -rf "${D:?}/$2"
}
echo "a game that's a folder, and a Switch game with its update, carry on too"
several 743 games/PS5/Folder a.bin data/b.bin
several 751 switch "Base [0100AAAA00000000][v0].nsp" "Base Update [0100AAAA00000800][v65536].nsp"

echo "RomM having trouble leaves what came; a server that can't carry on means starting over"
rm -rf "$D/games/PS5"; head -c 56000000 /dev/zero > "$D/filler"
get 742; r="$(ended 742)"; f="$D/games/PS5/Big 742.ffpkg"
[[ "$r" == "error|"*"the drive is full"* ]] || fail "full: $r"
came="$(stat -c %s "$f.part")"; rm "$D/filler"
again() { post /api/downloads/retry "{\"id\":$(rows 742 | cut -d'|' -f2)}" >/dev/null; r="$(ended 742)"; }
admin fault '{"mode":"content_error"}'; again
[[ "$r" == "error|"*"HTTP 502"* && "$(stat -c %s "$f.part")" == "$came" ]] || fail "after a 502: $r"
admin fault '{"mode":"content_whole"}'; again
[[ "$r" == "error|"* && ! -e "$f.part" ]] || fail "can't carry on: $r"
again; [[ "$r" == "done|"* ]] && cmp "$f" "$T/742" || fail "started over: $r"

echo "two at once: the warning counts both"
rm -rf "$D/games/PS5"; echo "150000000 200000000" > "$T/data/room"
post /api/downloads/clear >/dev/null
admin slow '{"path":"/api/roms/7431/","seconds":3}'
get 743
for _ in $(seq 1 40); do [[ "$(rows 743)" == downloading* ]] && break; sleep 0.1; done
sleep 0.5; get 751; r="$(ended 751)"
grep -q "Base: 120 MB to come with the other downloads, and the drive says it has 150 MB left" "$T/daemon.log" || fail "both: $r"
echo OK
