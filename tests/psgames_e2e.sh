#!/usr/bin/env bash
# The console's own games (the catalog's "PS4 and PS5 games", "console_games"),
# against tests/mock_romm.py, with the console's folders stood up under a temp
# folder and the PS5 catalog's own entry pointed at them:
#   - it's found where the console keeps its users, and only there
#   - packages, game folders and disk images land in the games folders, and
#     the folders and images go on ShadowMountPlus's list (off it again when
#     deleted), the user's own lines left alone
#   - a package goes to the console's installer once it's down (the host's
#     stands in: <data>/installs), a folder's packages in order; one the
#     console turns down stays, and Install hands it over again
#   - the library says which games are packages, and which are installed
#   - a game's save data goes up as the files in it, naming no user, a
#     <title id>.zip in a slot of its own, the first console user's only
#   - nothing moves either way while the game is open
#   - RomM's newer save goes over the one the console has, or in its place
#     when there's none, as whoever plays; never a save of another kind, and
#     what's there stays as it was when something goes wrong
#   make host && tests/psgames_e2e.sh   (the host build with SQLite)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"
MOCK_PORT=8897 WEB_PORT=8784
API="http://127.0.0.1:${WEB_PORT}" MOCK="http://127.0.0.1:${MOCK_PORT}"
trap 'kill $(jobs -p) 2>/dev/null || true; [[ -n "${KEEP_T:-}" ]] || rm -rf "$T"' EXIT

fail() { echo "FAIL: $*"; echo "--- daemon log"; tail -60 "$T/daemon.log"; exit 1; }
post() { curl -sf -X POST "$API$1" -d "${2:-{\}}"; }
count() { curl -sf "$API/api/status" | python3 -c "import json,sys; s=json.load(sys.stdin)['sync']; print(s['sync_count'] if not s['running'] else -1)"; }
wait_sync() { for _ in $(seq 1 60); do [[ "$(count)" -ge "$1" ]] && return 0; sleep 0.5; done; fail "sync #$1 did not finish"; }
# Twice: the first one counted may be a sync of its own that was under way (count says -1 then).
syncnow() { local n i; for i in 1 2; do wait_sync 0; n=$(count); [[ "$n" == -1 ]] && n=$(wait_sync 0; count); post /api/sync >/dev/null; wait_sync $((n + 1)); done; }
admin() { curl -sf -X POST "$MOCK/_admin/$1" -d "$2" >/dev/null; }
units() { # RomM's saves of a game, oldest first: name, emulator, slot and what's in each zip, a param.sfo as whose it is
  curl -sf "$MOCK/_admin/dump" | python3 -c "
import json,sys,io,zipfile,urllib.request,subprocess
def text(n, b):
    if not n.endswith(('.sfo', '.header')): return b.decode('latin-1')
    open('$T/sfo', 'wb').write(b)
    return subprocess.run([sys.executable, '$ROOT/tests/ps_saves.py', '$T', 'sfo-owner', '$T/sfo'], capture_output=True, text=True).stdout.strip()
for s in sorted(json.load(sys.stdin)['saves'], key=lambda s: s['id']):
    if s['rom_id'] != $1: continue
    z=zipfile.ZipFile(io.BytesIO(urllib.request.urlopen('$MOCK/_admin/save_content?id=%d' % s['id']).read()))
    print(s['file_name'].split(' [')[0], s['emulator'], s['slot'], ','.join('%s=%s' % (n, text(n, z.read(n))) for n in sorted(z.namelist()) if not n.endswith('.json')))"; }
saves() { python3 "$ROOT/tests/ps_saves.py" "$T" "$@"; }
opened() { wc -l < "$T/lists/opened" 2>/dev/null || echo 0; }
last_sync() { grep 'sync done' "$T/daemon.log" | tail -1; }
zip_b64() { python3 - "$@" <<'PY'
import base64, io, sys, zipfile
b = io.BytesIO()
with zipfile.ZipFile(b, "w") as z:
    for a in sys.argv[1:]:
        n, v = a.split("=", 1)
        z.writestr(n, v)
print(base64.b64encode(b.getvalue()).decode())
PY
}
theirs() { admin save "{\"rom_id\":$1,\"slot\":\"autosave-ps5-console\",\"file_name\":\"$2.zip\",\"emulator\":\"ps5-console\",\"content_b64\":\"$3\"}"; }
getjob() { for _ in $(seq 1 80); do [[ -e "$1" ]] && return 0; sleep 0.25; done; fail "$1 never came down: $(find "$T/games" "$T/games/PS4" 2>/dev/null)"; }

U=10000000 V=1000000a
printf '# mine\n/mnt/usb0/Some Game\n' > "$T/manual.lst.mine"
mkdir -p "$T/shadowmount" && cp "$T/manual.lst.mine" "$T/shadowmount/manual.lst"
mkdir -p "$T/data" "$T/homebrew" "$T/mnt" "$T/lists" "$T/home/$U" "$T/home/$V"
# The PS5 catalog's entry, its folders moved under $T; {console_users} is the platform's to fill in.
python3 - "$ROOT/platform/ps5/emulators.json" "$T" "$WEB_PORT" <<'PY'
import json, sys
src, root, port = sys.argv[1:4]
e = [e for e in json.load(open(src))["emulators"] if e["id"] == "ps-games"][0]
assert e["detect"] == ["{console_users}"] and e["profile"]["rom_dir"] == "{root}/games/PS5", e
assert [x["rom_dir"] for x in e["profile"]["platforms"] if "ps4" in x["romm"]] == ["{root}/games/PS4"], e
p = e["profile"]
p.update(root=root, ps_users=root + "/home", image_mounts=root + "/mnt", manual_list=root + "/shadowmount/manual.lst")
json.dump([dict(e, detect=[root + "/home"]), dict(e, id="ps-old", name="Unfilled", detect=["{console_users}"])], open(root + "/catalog.json", "w"))
json.dump({"web_port": int(port), "sync_interval_min": 0, "exit_delay_sec": 1, "profiles_custom": True,
           "profiles": [dict(p, id="ps-games", name="PS4 and PS5 games", enabled=True)]}, open(root + "/data/config.json", "w"))
PY
python3 "$ROOT/tests/mock_romm.py" $MOCK_PORT 2>"$T/mock.log" &
for _ in $(seq 1 40); do curl -sf "$MOCK/api/heartbeat" >/dev/null && break; sleep 0.25; done
start() {
  ROMM_SYNC_DATA="$T/data" ROMM_SYNC_HOMEBREW="$T/homebrew" ROMM_SYNC_APP_DIRS="$T/apps" ROMM_SYNC_FS_ROOTS="$T" \
    ROMM_SYNC_SAVE_LISTS="$T/lists" ROMM_SYNC_CATALOG="$T/catalog.json" "$ROOT/build/host/romm-sync" >>"$T/daemon.log" 2>&1 &
  DAEMON=$!
  for _ in $(seq 1 40); do curl -sf "$API/api/status" >/dev/null && break; sleep 0.25; done
}
start
sleep 2   # let the (unpaired, skipped) startup sync pass

echo "1. found where the console keeps its users (never by a placeholder nobody filled); each kind of game lands where it belongs"
admin platform '{"id":73,"slug":"ps4","name":"PlayStation 4"}'
admin platform '{"id":74,"slug":"ps5","name":"PlayStation 5"}'
admin rom '{"id":730,"platform_id":73,"name":"Bloodborne","fs_name":"Bloodborne [CUSA00900].pkg"}'
admin rom "$(python3 -c "import json; print(json.dumps({'id':740,'platform_id':74,'name':'Astro','fs_name':'Astro','files':[
  {'id':7401,'file_name':'param.json','sub':'sce_sys','content':'{\"titleId\": \"PPSA01325\"}'},
  {'id':7402,'file_name':'eboot.bin','sub':'','content':'ELF'},
  {'id':7403,'file_name':'readme.txt','sub':'','content':'part of the game'}]}))")"
admin rom '{"id":741,"platform_id":74,"name":"Plain Game","fs_name":"Plain Game.ffpkg"}'
post /api/pair/start "{\"server_url\":\"$MOCK\"}" >/dev/null
for _ in $(seq 1 20); do [[ "$(curl -sf "$API/api/status" | python3 -c "import json,sys; print(json.load(sys.stdin)['paired'])")" == True ]] && break; sleep 0.5; done
post /api/setup/finish '{"conflict_policy":"ask"}' >/dev/null
wait_sync 1
found=$(curl -sf "$API/api/setup/detect" | python3 -c "import json,sys; print(sorted(c.get('id','') for c in json.load(sys.stdin)))")
[[ "$found" == "['ps-games']" ]] || fail "the console's games must be offered once, by the users folder: $found"
for id in 730 740 741; do post /api/download "{\"rom_id\":$id,\"name\":\"g$id\"}" >/dev/null; done
getjob "$T/games/PS4/Bloodborne [CUSA00900].pkg"; getjob "$T/games/PS5/Astro/sce_sys/param.json"; getjob "$T/games/PS5/Plain Game.ffpkg"
[[ -f "$T/games/PS5/Astro/eboot.bin" && -f "$T/games/PS5/Astro/readme.txt" ]] || fail "a game folder must come down whole: $(find "$T/games/PS5/Astro")"
for _ in $(seq 1 40); do [[ -s "$T/data/installs" ]] && break; sleep 0.25; done
[[ "$(cat "$T/data/installs")" == "$T/games/PS4/Bloodborne [CUSA00900].pkg" ]] \
  || fail "the package, and only the package, must go to the console's installer: $(cat "$T/data/installs" 2>&1)"

for _ in $(seq 1 40); do [[ "$(wc -l < "$T/shadowmount/manual.lst")" == 4 ]] && break; sleep 0.25; done
[[ "$(sort "$T/shadowmount/manual.lst")" == "$(printf '%s\n' '# mine' '/mnt/usb0/Some Game' "$T/games/PS5/Astro" "$T/games/PS5/Plain Game.ffpkg" | sort)" ]] \
  || fail "the game folder and the disk image, and no package, must join ShadowMountPlus's list beside the user's lines: $(cat "$T/shadowmount/manual.lst")"

echo "2. save data goes up as the files in it, naming nobody, in a slot of its own; the other console user's stays"
saves put $U CUSA00900 SAVEDATA00 ps4 data=one deep/er/.hidden=two
saves put $U PPSA01325 sce_sdmemory ps5h astro=one
saves put $V CUSA00900 SAVEDATA00 ps4 data=not-mine
mine=$(saves show $U CUSA00900) theirs_was=$(saves show $V CUSA00900)
syncnow
[[ "$(units 730)" == "CUSA00900 ps5-console autosave-ps5-console-files CUSA00900/SAVEDATA00/data=one,CUSA00900/SAVEDATA00/deep/er/.hidden=two,CUSA00900/SAVEDATA00/sce_sys/icon0.png=picture of SAVEDATA00,CUSA00900/SAVEDATA00/sce_sys/param.sfo=nobody" ]] \
  || fail "a PS4 game's save must go up as its files, naming nobody: $(units 730)"
[[ "$(units 740)" == "PPSA01325 ps5-console autosave-ps5-console-files PPSA01325/_rommps/sce_sdmemory.header=nobody,PPSA01325/sce_sdmemory/astro=one,PPSA01325/sce_sdmemory/sce_sys/icon0.png=picture of sce_sdmemory,PPSA01325/sce_sdmemory/sce_sys/param.sfo=none" ]] \
  || fail "a PS5 game's save must bring the header its param.sfo is in, naming nobody: $(units 740)"
[[ "$(saves show $U CUSA00900)" == "$mine" ]] || fail "uploading a save changed it: $(saves show $U CUSA00900)"
was=$(opened)
syncnow
[[ "$(units 730 | wc -l)" == 1 && "$(opened)" == "$was" ]] || fail "a save that didn't change was opened or sent again: $(units 730) ($was, now $(opened))"
sleep 1.1; saves put $U CUSA00900 SAVEDATA00 ps4 data=one
syncnow
[[ "$(units 730 | wc -l)" == 1 ]] || fail "a save written again with the same in it went up again: $(units 730)"

echo "3. nothing goes up while the game is open; it does once it's closed"
echo CUSA00900 > "$T/data/alive"
sleep 1.1; saves put $U CUSA00900 SAVEDATA00 ps4 data=two
was=$(opened)
syncnow
[[ "$(units 730 | wc -l)" == 1 && "$(opened)" == "$was" ]] || fail "a save was opened or went up while its game was open: $(units 730)"
rm "$T/data/alive"
syncnow
[[ "$(units 730 | tail -1)" == *"/data=two,"* ]] || fail "save data didn't go up once the game closed: $(units 730)"

content() { curl -sf "$MOCK/_admin/dump" | python3 -c "
import json,sys,base64,io,zipfile,urllib.request
s=max((s for s in json.load(sys.stdin)['saves'] if s['rom_id'] == $1 and s['slot'].endswith('-files')), key=lambda s: s['id'])
a=zipfile.ZipFile(io.BytesIO(urllib.request.urlopen('$MOCK/_admin/save_content?id=%d' % s['id']).read())); b=io.BytesIO()
with zipfile.ZipFile(b,'w') as z:
    for n in a.namelist(): z.writestr(n, '$3' if n.endswith('/$2') else a.read(n))
print(base64.b64encode(b.getvalue()).decode())"; }
newer() { admin save "{\"rom_id\":$1,\"slot\":\"autosave-ps5-console-files\",\"file_name\":\"$2.zip\",\"emulator\":\"ps5-console\",\"content_b64\":\"$(content "$1" "$3" "$4")\"}"; }
echo "4. RomM's newer save goes over the console's once the game is closed, as this user's"
sleep 1.1
newer 730 CUSA00900 data three
echo CUSA00900 > "$T/data/alive"
syncnow
[[ "$(saves show $U CUSA00900)" == *"data=two,"* ]] || fail "RomM's save came down onto a game that was open"
grep -q "its save comes down once the game is closed" "$T/daemon.log" || fail "no word that RomM's save waits for the game to close"
[[ "$(last_sync)" == *" 0 failed"* ]] || fail "a save waiting for its game to close counted as a failure"
rm "$T/data/alive"
syncnow
[[ "$(saves show $U CUSA00900)" == "SAVEDATA00 data=three,deep/er/.hidden=two,empty/ of $U key ok | Slot of SAVEDATA00/16/0/3/512 own | 600" ]] \
  || fail "RomM's newer save must be made this user's own: $(saves show $U CUSA00900)"
[[ "$(cat "$T/home/$U/savedata_meta/user/CUSA00900/SAVEDATA00_icon0.png")" == "picture of SAVEDATA00" ]] || fail "no picture beside the save"
[[ "$(saves show $V CUSA00900)" == "$theirs_was" ]] || fail "the other console user's save was touched"
n=$(units 730 | wc -l)
syncnow
[[ "$(units 730 | wc -l)" == "$n" ]] || fail "the save that just came down went up again: $(units 730)"
python3 -c "import sys,zipfile; assert zipfile.ZipFile(sys.argv[1]).read('CUSA00900/SAVEDATA00/data') == b'two'" "$(ls "$T/data/backups/730/"* | tail -1)" \
  || fail "what was there wasn't backed up: $(find "$T/data/backups")"

echo "5. what's there stays as it was when anything goes wrong on the way"
sleep 1.1
newer 730 CUSA00900 data four
before=$(saves show $U CUSA00900)
for call in rights mount make; do
  echo $call > "$T/lists/fail"; syncnow
  [[ "$(saves show $U CUSA00900)" == "$before" ]] || fail "a save changed though the console refused to $call: $(saves show $U CUSA00900)"
done
rm "$T/lists/fail"
there="$T/home/$U/savedata/CUSA00900"; at=$(stat -c %i "$there"/*)
# The game opened while its save was being made: not onto a game that has it open.
echo "opened CUSA00900" > "$T/lists/fail"; waits=$(grep -c "its save comes down once the game is closed" "$T/daemon.log")
syncnow
[[ -e "$T/data/alive" ]] || fail "no save was made, so this tests nothing"
[[ "$(saves show $U CUSA00900)" == "$before" && "$(stat -c %i "$there"/*)" == "$at" ]] || fail "the save changed under a game opened meanwhile"
[[ "$(grep -c "its save comes down once the game is closed" "$T/daemon.log")" == $((waits + 1)) && "$(last_sync)" == *" 0 failed"* ]] || fail "the save must wait for the game to close"
rm "$T/lists/fail"
newest=$(units 730 | wc -l); id=$(curl -s "$API/api/history?rom_id=730" | python3 -c "import json,sys; print(json.load(sys.stdin)['saves'][0]['id'])")
curl -s -X POST "$API/api/restore" -d "{\"kind\":\"save\",\"id\":$id}" | grep -q "the game is open" || fail "restoring with the game open must say why not"
[[ "$(saves show $U CUSA00900)" == "$before" && "$(units 730 | wc -l)" == "$newest" ]] || fail "restored under an open game"
rm "$T/data/alive"
rm -f "$T/locked"; (exec python3 "$ROOT/tests/ps_saves.py" "$T" lock $U CUSA00900) & LOCK=$!
for _ in $(seq 1 40); do [[ -e "$T/locked" ]] && break; sleep 0.1; done
syncnow; kill $LOCK
grep -q "list of saves can't be changed now" "$T/daemon.log" || fail "the console held its list, and that wasn't noticed"
[[ "$(saves show $U CUSA00900)" == "$before" && "$(stat -c %i "$there"/*)" == "$at" ]] || fail "files were moved while the console held its list"
saves refuse $U CUSA00900 on # the image and its key are in place by then
syncnow; saves refuse $U CUSA00900 off
[[ "$(saves show $U CUSA00900)" == "$before" ]] || fail "half a save was left in place: $(saves show $U CUSA00900) / $(ls "$there")"
grep -q "the console's save is as it was before RomM's" "$T/daemon.log" || fail "it didn't get as far as putting it back"
# The power cut with only the image in place: put back before anything else, not while the game is open.
mv "$there/sdimg_SAVEDATA00" "$there/sdimg_SAVEDATA00.old"; echo another > "$there/sdimg_SAVEDATA00"
printf '= %s\n= %s\n' "$there/sdimg_SAVEDATA00" "$there/SAVEDATA00.bin" > "$T/data/ps-saves/$U/CUSA00900.unfinished"
echo CUSA00900 > "$T/data/alive"; syncnow; rm "$T/data/alive"
[[ "$(cat "$there/sdimg_SAVEDATA00")" == another ]] || fail "files were moved while the game was open"
echo make > "$T/lists/fail"; syncnow; rm "$T/lists/fail"
[[ "$(saves show $U CUSA00900)" == "$before" && ! -e "$T/data/ps-saves/$U/CUSA00900.unfinished" ]] || fail "cut short, and not put back: $(saves show $U CUSA00900) / $(ls "$there")"
syncnow
[[ "$(saves show $U CUSA00900)" == *"data=four,"*" own | 600" ]] || fail "it must come down once nothing's wrong: $(saves show $U CUSA00900)"
[[ -z "$(ls "$T/data/ps-saves/mnt")$(find "$T/data/ps-saves" -name 'new-*')" ]] || fail "something was left behind: $(find "$T/data/ps-saves")"

same=$(cd "$T/data/backups/730" && for f in *; do python3 -c "import sys,zipfile; print(zipfile.ZipFile(sys.argv[1]).read('CUSA00900/SAVEDATA00/data'))" "$f"; done | uniq -d)
[[ -z "$same" ]] || fail "the same save was backed up again each time RomM's couldn't be put in place"

echo "6. other kinds of save are left on RomM: an emulator's, and the images that went up before"
sleep 1.1
before=$(saves show $U CUSA00900)
admin save "{\"rom_id\":730,\"slot\":\"autosave-ps5-console-files\",\"file_name\":\"CUSA00900.zip\",\"emulator\":\"ps5-console\",\"content_b64\":\"$(zip_b64 CUSA00900/SAVEDATA00/data=shadps4 CUSA00900/SAVEDATA00/sce_sys/param.sfo=sfo)\"}"
theirs 730 CUSA00900 "$(zip_b64 CUSA00900/sdimg_SAVEDATA00=image CUSA00900/SAVEDATA00.bin=key)"
n=$(units 730 | wc -l)
syncnow
[[ "$(saves show $U CUSA00900)" == "$before" ]] || fail "a save of another kind took the console's place: $(saves show $U CUSA00900)"
grep -q "isn't one RommPS took out of the console's save data for CUSA00900" "$T/daemon.log" || fail "no word on the save that was left on RomM"
units 730 | grep -q "autosave-ps5-console CUSA00900/SAVEDATA00.bin=key,CUSA00900/sdimg_SAVEDATA00=image" || fail "the image that went up before must stay on RomM: $(units 730)"

echo "6a. an image that went up before 1.5.2 is no second save here"
kill $DAEMON; wait $DAEMON 2>/dev/null || true
python3 - "$T/data/state.json" "$T/home/$U/savedata" <<'PY'
import json, sys
path, there = sys.argv[1:3]
s = json.load(open(path))
old = {"rom_id": 730, "slot": "autosave-ps5-console", "hash": "0" * 32, "server_hash": "0" * 32, "mtime": 1, "size": 1, "save_id": 1, "synced_at": 1}
s["saves"][there + "/CUSA00900#CUSA00900"] = old
s["saves"][there + "/CUSA00901#CUSA00901"] = dict(old, rom_id=799) # nothing newer of this one
json.dump(s, open(path, "w"))
PY
start; wait_sync 1
tracked() { curl -sf "$API/api/tracked?rom_id=$1" | python3 -c "import json,sys; print(sum(len(g['files']) for p in json.load(sys.stdin)['platforms'] for g in p['games']))"; }
grep -q 'savedata/CUSA00900#CUSA00900' "$T/data/state.json" || fail "the old record is gone, so this shows nothing"
[[ "$(tracked 730) $(tracked 799)" == "1 1" ]] || fail "one save must be listed once: $(tracked 730) $(tracked 799)"

echo "6b. a game without a save gets RomM's; one with the account in the game's own files stays on the console"
saves put $U PPSA01325 second ps5 more=two
syncnow
[[ "$(units 740 | tail -1)" == *"/second/more=two,"* ]] || fail "a second save must go along: $(units 740)"
both=$(saves show $U PPSA01325)
saves drop $U PPSA01325
syncnow
[[ "$(saves show $U PPSA01325)" == "$both" && "$both" == *"of $U v7 "*"16/8/3/1024 own"* ]] || fail "both saves must be made again: $(saves show $U PPSA01325), not $both"
sleep 1.1; saves put $U PPSA01325 second ps5 more=@account
n=$(units 740 | wc -l)
syncnow
[[ "$(units 740 | wc -l)" == "$n" ]] || fail "a save with the account number in it went up: $(units 740)"
grep -q "second has the account number in the game's own files too" "$T/daemon.log" || fail "no word on why it stays"
grep -q "Its save only stays on this console" "$T/daemon.log" || fail "the user wasn't told that it stays"
was=$(opened)
syncnow
[[ "$(opened)" == "$was" ]] || fail "a save that was turned down was opened again without a change"

echo "6b2. a save the console calls broken doesn't hold up the game's others, and RomM's good one goes over it"
sleep 1.1; saves put $U PPSA01325 second ps5 more=three
syncnow
sleep 1.1; saves put $U PPSA01325 second ps5 more=half; saves broken $U PPSA01325 second
saves put $U PPSA01325 third ps5 x=half; saves broken $U PPSA01325 third
saves put $U PPSA01325 sce_sdmemory ps5h astro=six
syncnow
last=$(units 740 | tail -1)
[[ "$last" == *"/sce_sdmemory/astro=six,"* && "$last" == *"/second/more=three,"* && "$last" != *"/third/"* ]] || fail "the whole save must go up, with the broken one's last good copy: $last"
grep -q "Part of its save is broken on this console: the rest syncs" "$T/daemon.log" || fail "the user wasn't told that a part is broken"
n=$(units 740 | wc -l) was=$(opened)
syncnow
[[ "$(units 740 | wc -l)" == "$n" && "$(opened)" == "$was" ]] || fail "a broken save must change nothing by itself: $(units 740)"
[[ "$(grep -c "the console calls third broken" "$T/daemon.log")" == 1 ]] || fail "a broken save must be logged once"
good=$(python3 - "$MOCK" <<'PY'
import base64, io, json, sys, urllib.request, zipfile
get = lambda p: urllib.request.urlopen(sys.argv[1] + "/_admin/" + p).read()
last = max((s for s in json.loads(get("dump"))["saves"] if s["rom_id"] == 740), key=lambda s: s["id"])
old, b = zipfile.ZipFile(io.BytesIO(get("save_content?id=%d" % last["id"]))), io.BytesIO()
with zipfile.ZipFile(b, "w") as z:
    for n in old.namelist():
        z.writestr(n, b"seven" if n.endswith("/astro") else old.read(n))
print(base64.b64encode(b.getvalue()).decode())
PY
)
sleep 1.1; admin save "{\"rom_id\":740,\"slot\":\"autosave-ps5-console-files\",\"file_name\":\"PPSA01325.zip\",\"emulator\":\"ps5-console\",\"content_b64\":\"$good\"}"
syncnow
now=$(saves show $U PPSA01325)
[[ "$now" == *"astro=seven,"* && "$now" == *"second "*"more=three of $U key ok | "*" own |"* ]] || fail "RomM's good save must go over the broken one: $now"
[[ "$now" == *"third "*"x=half of $U "* ]] || fail "a broken save RomM has none of must stay: $now"
saves drop $U PPSA01325
saves put $U PPSA01325 only ps5 x=half; saves broken $U PPSA01325 only
n=$(units 740 | wc -l)
syncnow
[[ "$(units 740 | wc -l)" == "$n" && "$(saves show $U PPSA01325)" == "only "* && "$(saves show $U PPSA01325 | wc -l)" == 1 ]] || fail "with only a broken save, nothing goes either way: $(saves show $U PPSA01325)"

echo "6c. a disk image's title id comes from where it's mounted; another user gets RomM's saves as their own, once they've saved in any game"
mkdir -p "$T/mnt/Plain Game_9f8e21/sce_sys"; echo '{"titleId":"PPSA07777"}' > "$T/mnt/Plain Game_9f8e21/sce_sys/param.json"
saves put $U PPSA07777 slot ps5 plain=one
syncnow
[[ "$(units 741)" == "PPSA07777 "*"/slot/plain=one,"* ]] || fail "the mounted image's title id must name its save: $(units 741)"
sleep 1.1; saves put $U CUSA00900 SAVEDATA00 ps4 data=five
syncnow
[[ "$(units 730 | tail -1)" == *"-files "*"/data=five,"* ]] || fail "saved again here, it goes up over the one of another kind: $(units 730)"
user() { kill $DAEMON; wait $DAEMON 2>/dev/null || true; python3 - "$T/data/config.json" "$1" <<'PY'
import json, sys
c = json.load(open(sys.argv[1])); c["profiles"][0]["ps_user"] = sys.argv[2]; json.dump(c, open(sys.argv[1], "w"))
PY
  start; sleep 1; syncnow; }
mkdir -p "$T/home/1000000b"
user 1000000b
[[ -z "$(find "$T/home/1000000b" -name 'sdimg_*')" ]] || fail "a save was made for a user whose account isn't known: $(find "$T/home/1000000b")"
grep -q "RomM's save waits until this user of the console has saved in any game" "$T/daemon.log" || fail "no word that RomM's save waits"
saves user 1000000b
syncnow
[[ "$(saves show 1000000b PPSA07777)" == "slot empty/,plain=one of 1000000b key ok | Slot of slot/8/0/3/512 own | 600" ]] && fail "(unreachable: a PS5 list this user doesn't have)"
[[ -z "$(find "$T/home/1000000b/savedata_prospero" -name 'sdimg_*' 2>/dev/null)" ]] || fail "a save the console has no list for must not stay behind"
saves put 1000000b PPSA00001 x ps5 x=x
syncnow
[[ "$(saves show 1000000b PPSA07777)" == "slot empty/,plain=one of 1000000b key ok | Slot of slot/8/0/3/512 own | 600" ]] \
  || fail "another user must get RomM's save as their own: $(saves show 1000000b PPSA07777)"
[[ "$(saves show 1000000b CUSA00900)" == *"data=five,"*" of 1000000b key ok "*" own | 600" ]] || fail "a PS4 save too: $(saves show 1000000b CUSA00900)"
user $U

echo "7. the library says which games are packages, and whether the console has them installed"
item() { curl -sf "$API/api/roms?platform_id=$1&limit=${3:-60}" | python3 -c "
import json,sys; g=[i for i in json.load(sys.stdin)['items'] if i['id'] == $2][0]; print(g.get('installed'), g.get('package'), g.get('app_installed'))"; }
[[ "$(item 73 730)" == "True True False" ]] || fail "a package that's down and not installed yet: $(item 73 730)"
[[ "$(item 74 740)" == "True None None" && "$(item 74 741)" == "True None None" ]] || fail "a game folder or a disk image is no package: $(item 74 740) / $(item 74 741)"
mkdir -p "$T/apps/CUSA00900"
[[ "$(item 73 730)" == "True True True" ]] || fail "a package the console installed must say so: $(item 73 730)"
sent=$(wc -l < "$T/data/installs")
r=$(curl -s -X POST "$API/api/install" -d '{"rom_id":730}')
[[ "$r" == *"CUSA00900 is installed already"* && "$(wc -l < "$T/data/installs")" == "$sent" ]] \
  || fail "a game the console has installed must never go to its installer again: $r"

echo "8. a package the console turns down stays where it is; Install hands it over again"
job() { curl -sf "$API/api/downloads" | python3 -c "import json,sys; d=[d for d in json.load(sys.stdin) if d.get('rom_id') == $1]; print((d[0]['status'] + '|' + d[0].get('error','')) if d else '')"; }
admin rom '{"id":731,"platform_id":73,"name":"Second","fs_name":"Second [CUSA00901].pkg"}'
[[ "$(item 73 731 61)" == "False True None" ]] || fail "a package not down yet: $(item 73 731 61)"   # (a page size not asked for yet: RomM's list as it is now)
echo "the console's installer said 0x80990015" > "$T/data/install_fail"
post /api/download '{"rom_id":731,"name":"Second"}' >/dev/null
for _ in $(seq 1 80); do [[ "$(job 731)" == error* ]] && break; sleep 0.25; done
[[ "$(job 731)" == "error|Downloaded, but not installed: the console's installer said 0x80990015" ]] || fail "a refused install must say so: $(job 731)"
[[ -f "$T/games/PS4/Second [CUSA00901].pkg" ]] || fail "the package must stay when the console turns it down"
r=$(curl -s -X POST "$API/api/install" -d '{"rom_id":731}')
[[ "$r" == *"0x80990015"* ]] || fail "Install must pass on what the console said: $r"
rm "$T/data/install_fail"
post /api/install '{"rom_id":731}' >/dev/null || fail "Install of a package that's here must go through"
[[ "$(tail -1 "$T/data/installs")" == "$T/games/PS4/Second [CUSA00901].pkg" ]] || fail "Install didn't hand the package over: $(cat "$T/data/installs")"
r=$(curl -s -X POST "$API/api/install" -d '{"rom_id":740}')
[[ "$r" == *"no package of this game"* ]] || fail "a game folder has nothing to install: $r"

echo "9. a folder of packages: the game, then its update, each handed over"
admin rom "$(python3 -c "import json; print(json.dumps({'id':732,'platform_id':73,'name':'Third','fs_name':'Third [CUSA00902]','files':[
  {'id':7321,'file_name':'UP0001-CUSA00902_00-THIRD00000000000-A0101-V0105.pkg','sub':'','content':'patch'},
  {'id':7322,'file_name':'UP0001-CUSA00902_00-THIRD00000000000-A0100-V0100.pkg','sub':'','content':'game'}]}))")"
[[ "$(item 73 732 62)" == "False True None" ]] || fail "a folder of packages is a package game: $(item 73 732 62)"
post /api/download '{"rom_id":732,"name":"Third"}' >/dev/null
for _ in $(seq 1 80); do [[ "$(job 732)" == done* ]] && break; sleep 0.25; done
[[ "$(tail -2 "$T/data/installs" | sed "s|$T/games/PS4/Third \[CUSA00902\]/||" | tr '\n' ' ')" == "UP0001-CUSA00902_00-THIRD00000000000-A0100-V0100.pkg UP0001-CUSA00902_00-THIRD00000000000-A0101-V0105.pkg " ]] \
  || fail "a folder's packages must go over game first: $(cat "$T/data/installs")"

echo "10. a deleted game comes off ShadowMountPlus's list; the user's lines and the other game stay"
post /api/delete '{"rom_id":741}' >/dev/null
[[ ! -e "$T/games/PS5/Plain Game.ffpkg" ]] || fail "the disk image wasn't deleted"
[[ "$(cat "$T/shadowmount/manual.lst")" == "$(printf '%s\n' '# mine' '/mnt/usb0/Some Game' "$T/games/PS5/Astro")" ]] \
  || fail "only the deleted game's line may go: $(cat "$T/shadowmount/manual.lst")"

echo "11. a package the console has finished installing is deleted; the game stays one of the console's"
PKG="$T/games/PS4/Bloodborne [CUSA00900].pkg"
size=$(stat -c %s "$PKG")
head -c "$size" /dev/zero > "$T/apps/CUSA00900/app.pkg"
[[ "$(item 73 730 63)" == "True True True" && "$(stat -c %s "$PKG")" == "$size" ]] || fail "a package the console is still writing its copy of must stay: $(stat -c %s "$PKG")"
touch -d '1 hour ago' "$T/apps/CUSA00900/app.pkg"
[[ "$(item 73 730 63)" == "True True True" ]] || fail "an installed game is still on the console: $(item 73 730 63)"
[[ -f "$PKG" && ! -s "$PKG" ]] || fail "the installed package wasn't emptied: $(ls -la "$T/games/PS4")"
r=$(curl -s -X POST "$API/api/install" -d '{"rom_id":730}')
[[ "$r" == *"installed already"* ]] || fail "what's left of an installed package isn't installed again: $r"
sleep 1.1; saves put $U CUSA00900 SAVE0001 ps4 data=progress-later
syncnow
[[ -f "$PKG" ]] || fail "a sync must leave an installed game's record alone"
units 730 | tail -1 | grep -q progress-later || fail "an installed game's save must still go up"

echo "12. a game uninstalled from the console's own menus comes off the library's installed games"
PKG2="$T/games/PS4/Second [CUSA00901].pkg"
mkdir -p "$T/apps/CUSA00901"
head -c "$(stat -c %s "$PKG2")" /dev/zero > "$T/apps/CUSA00901/app.pkg"
touch -d '1 hour ago' "$T/apps/CUSA00901/app.pkg"
[[ "$(item 73 731 64)" == "True True True" && ! -s "$PKG2" ]] || fail "the second package wasn't settled: $(item 73 731 64)"
rm -rf "$T/apps/CUSA00901"
[[ "$(item 73 731 64)" == "False True None" ]] || fail "a game uninstalled on the console must read as not here: $(item 73 731 64)"
[[ ! -e "$PKG2" ]] || fail "what was left of the uninstalled game's package must go"

echo "13. deleting an installed game uninstalls it"
post /api/delete '{"rom_id":730}' >/dev/null || fail "an installed game must delete"
[[ "$(cat "$T/data/uninstalls")" == "CUSA00900" ]] || fail "the console wasn't asked to uninstall it: $(cat "$T/data/uninstalls" 2>&1)"
[[ ! -e "$PKG" && ! -e "$T/apps/CUSA00900" ]] || fail "the uninstalled game left something behind"
[[ "$(item 73 730 63)" == "False True None" ]] || fail "an uninstalled game must read as not here: $(item 73 730 63)"
[[ -f "$T/home/$U/savedata/CUSA00900/sdimg_SAVE0001" ]] || fail "uninstalling must leave the save"

echo "14. a game the console already has installed is one of the library's installed games"
admin rom '{"id":733,"platform_id":73,"name":"Fourth","fs_name":"Fourth [CUSA00903].pkg"}'
[[ "$(item 73 733 66)" == "False True None" ]] || fail "a package that's neither here nor installed: $(item 73 733 66)"
mkdir -p "$T/apps/CUSA00903"
[[ "$(item 73 733 67)" == "True True True" ]] || fail "a game installed on the console must read as installed: $(item 73 733 67)"
[[ -f "$T/games/PS4/Fourth [CUSA00903].pkg" && ! -s "$T/games/PS4/Fourth [CUSA00903].pkg" ]] || fail "an installed game gets its empty file: $(ls -la "$T/games/PS4")"
[[ ! -s "$T/data/installs" || "$(grep -c Fourth "$T/data/installs")" == 0 ]] || fail "a game that's installed already was installed again"

echo PASS
