#!/usr/bin/env python3
"""The console's saves for tests/psgames_e2e.sh, as platform/host/platform.c
stands in for them: images, what's in them, their param.sfo, and the lists.

  ps_saves.py <root> put <user> <title> <name> <kind> <file>=<text>...
      kind: ps4, ps5 (its param.sfo among the files) or ps5h (in the header).
      Over a save that's there, only the files change, as a game writes them.
  ps_saves.py <root> user <user>            a user with one save of another game
  ps_saves.py <root> drop <user> <title>    the game's saves deleted, as in the console's settings
  ps_saves.py <root> lock <user> <title>    nobody else changes their list until this is killed
  ps_saves.py <root> refuse <user> <title> <on | off>   their list takes no changes
  ps_saves.py <root> broken <user> <title> <name>       the console calls this save broken
  ps_saves.py <root> show <user> <title>    each save: its files, owner and row
  ps_saves.py <root> sfo-owner <param.sfo | header>
"""
import os, shutil, sqlite3, struct, sys, time

ROOT = sys.argv[1]
COLUMNS = ("title_id dir_name main_title sub_title detail tmp_dir_name is_broken user_param blocks free_blocks size_kib mtime "
           "fake_broken account_id user_id faked_owner cloud_icon_url cloud_revision game_title_id system_blocks "
           "convert_performance account_id_in_usb_path").split()


def account(user):
    return 0x1122334455000000 + int(user, 16) % 0x1000000


def sfo(user):
    """A param.sfo that names user as the console does (None: nobody)."""
    who = struct.pack("<Q", account(user)) if user else bytes(8)
    params = bytearray(1024)
    params[4:8] = struct.pack("<I", int(user, 16) if user else 0)
    entries = [("ACCOUNT_ID", 4, who), ("MAINTITLE", 0x204, b"A save\0".ljust(128, b"\0")), ("PARAMS", 4, bytes(params))]
    keys, data, index = b"", b"", b""
    for key, fmt, value in entries:
        index += struct.pack("<HHIII", len(keys), fmt, len(value), len(value), len(data))
        keys += key.encode() + b"\0"
        data += value
    keys += bytes(-len(keys) % 4)
    at = 20 + len(index)
    return struct.pack("<4sIIII", b"\0PSF", 0x101, at, at + len(keys), len(entries)) + index + keys + data


def sfo_owner(b):
    if b[:8] == b"PS5PARAM":
        b = b[20:]
    if b[:4] != b"\0PSF":
        return "none"
    _, _, keys, data, n = struct.unpack_from("<4sIIII", b)
    got = {}
    for i in range(n):
        k, _, size, _, at = struct.unpack_from("<HHIII", b, 20 + 16 * i)
        name = b[keys + k:b.index(b"\0", keys + k)].decode()
        got[name] = b[data + at:data + at + size]
    who, user = struct.unpack("<Q", got["ACCOUNT_ID"])[0], struct.unpack_from("<I", got["PARAMS"], 4)[0]
    return "nobody" if not who and not user else "%08x" % user if who == account("%08x" % user) else "MIXED"


def list_of(user, title):
    kind = "savedata" if title.startswith("CUSA") else "savedata_prospero"
    return kind, f"{ROOT}/lists/{kind}/{user}/db/user/savedata.db"


def open_list(path):
    new = not os.path.exists(path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    db = sqlite3.connect(path)
    if new:
        db.execute("CREATE TABLE savedata (id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, %s)" % ", ".join(
            c + (" NOT NULL" if c in ("title_id", "dir_name", "main_title", "mtime", "game_title_id") else "") for c in COLUMNS))
    return db


def put(user, title, name, kind, *files):
    where, path = list_of(user, title)
    folder = f"{ROOT}/home/{user}/{where}/{title}"
    image, inside = f"{folder}/sdimg_{name}", f"{ROOT}/lists/images/{user}-{title}-{name}"
    if os.path.exists(image):  # it may have been made anew since
        with open(image, "rb") as f:
            f.seek(0x400)
            inside = f"{ROOT}/lists/images/" + f.read(63).split(b"\0")[0].decode()
    new = not os.path.exists(inside)
    if new:
        os.makedirs(folder, exist_ok=True)
        os.makedirs(inside + "/files/sce_sys")
        os.makedirs(inside + "/files/empty")  # an empty folder is part of a save too
        blocks, system, block = {"ps4": (16, 0, 0x8000), "ps5": (8, 0, 0x10000), "ps5h": (16, 8, 0x10000)}[kind]
        with open(image, "wb") as f:
            f.write(struct.pack("<QQ", 1 if kind == "ps4" else 2, 20130315).ljust(0x400, b"\0") + os.path.basename(inside).encode())
            f.truncate(blocks * block)
        # The header's owner counts; the file beside it only holds its place.
        open(inside + "/files/sce_sys/param.sfo", "wb").write(bytes(3072) if kind == "ps5h" else sfo(user))
        open(inside + "/files/sce_sys/icon0.png", "wb").write(b"picture of " + name.encode())
        if kind == "ps4":
            key = b"pfsSKKey" + inside[-60:].encode().ljust(88)
            open(inside + "/key", "wb").write(key)
            open(f"{folder}/{name}.bin", "wb").write(key)
        if kind == "ps5h":
            s = sfo(user)
            open(inside + "/header", "wb").write((struct.pack("<8sIII", b"PS5PARAM", 7, len(s), 20) + s).ljust(0x8000, b"\0"))
        db = open_list(path)
        row = dict.fromkeys(COLUMNS, 0) | dict(title_id=title, dir_name=name, main_title="Slot of " + name, sub_title="", detail="",
            tmp_dir_name="", blocks=blocks, free_blocks=3, size_kib=blocks * block // 1024, mtime="2026-01-02T03:04:05.00Z",
            account_id=account(user), user_id=int(user, 16), cloud_icon_url="", game_title_id=title, system_blocks=system,
            account_id_in_usb_path="usb-%x" % account(user))
        db.execute("INSERT INTO savedata (%s) VALUES (%s)" % (",".join(COLUMNS), ",".join("?" * len(COLUMNS))), [row[c] for c in COLUMNS])
        db.commit()
    for f in files:
        rel, text = f.split("=", 1)
        os.makedirs(os.path.dirname(f"{inside}/files/{rel}"), exist_ok=True)
        data = struct.pack("<Q", account(user)) if text == "@account" else text.encode()
        open(f"{inside}/files/{rel}", "wb").write(data)
    os.utime(image)
    os.chmod(image, 0o600)  # as the console has them


def show(user, title):
    where, path = list_of(user, title)
    folder = f"{ROOT}/home/{user}/{where}/{title}"
    for image in sorted(f for f in (os.listdir(folder) if os.path.isdir(folder) else []) if f != "sce_sys"):
        if not image.startswith("sdimg_"):
            if not os.path.exists(f"{folder}/sdimg_{image[:-4]}") or not image.endswith(".bin"):
                print("STRAY", image)
            continue
        name = image[6:]
        with open(f"{folder}/{image}", "rb") as f:
            f.seek(0x400)
            inside = f"{ROOT}/lists/images/" + f.read(63).split(b"\0")[0].decode()
        got = []
        for d, folders, files in os.walk(inside + "/files"):
            got += [os.path.relpath(f"{d}/{x}", inside + "/files") + "/" for x in folders if not os.listdir(f"{d}/{x}")]
            got += ["%s=%s" % (os.path.relpath(f"{d}/{x}", inside + "/files"), open(f"{d}/{x}", "rb").read().decode()) for x in files if "sce_sys" not in d]
        header = os.path.exists(inside + "/header")
        owner = sfo_owner(open(inside + ("/header" if header else "/files/sce_sys/param.sfo"), "rb").read())
        if header:
            owner += " v%d" % struct.unpack_from("<I", open(inside + "/header", "rb").read(), 8)
        key = f"{folder}/{name}.bin"
        ok = not os.path.exists(inside + "/key") or open(key, "rb").read() == open(inside + "/key", "rb").read()
        db = open_list(path)
        rows = db.execute("SELECT main_title, blocks, system_blocks, free_blocks, size_kib, account_id, user_id, account_id_in_usb_path, is_broken "
                          "FROM savedata WHERE title_id = ? AND dir_name = ?", (title, name)).fetchall()
        said = "no row" if not rows else "%d ROWS" % len(rows) if len(rows) > 1 else "%s/%s/%s/%s/%s %s" % (*rows[0][:5], "own" if rows[0][5:] == (
            account(user), int(user, 16), "usb-%x" % account(user), 0) else "NOT THEIRS")
        print(name, ",".join(sorted(got)), "of", owner, "key ok" if ok else "BAD KEY", "|", said, "|", oct(os.stat(f"{folder}/{image}").st_mode & 0o777)[2:])


def drop(user, title):
    where, path = list_of(user, title)
    shutil.rmtree(f"{ROOT}/home/{user}/{where}/{title}")
    db = open_list(path)
    db.execute("DELETE FROM savedata WHERE title_id = ?", (title,))
    db.commit()


cmd, args = sys.argv[2], sys.argv[3:]
if cmd == "put":
    put(*args)
elif cmd == "user":
    put(args[0], "CUSA99999", "save", "ps4", "x=x")
elif cmd == "lock":  # as while the console writes to it: it can be read, not changed
    db = open_list(list_of(*args)[1])
    db.execute("BEGIN IMMEDIATE")
    open(ROOT + "/locked", "w").close()
    time.sleep(60)
elif cmd == "refuse":  # the list can be held, but takes no line
    db = open_list(list_of(*args[:2])[1])
    db.execute("DROP TRIGGER IF EXISTS no")
    if args[2] == "on":
        db.execute("CREATE TRIGGER no BEFORE UPDATE ON savedata BEGIN SELECT RAISE(ABORT, 'refused'); END")
    db.commit()
elif cmd == "broken":
    db = open_list(list_of(*args[:2])[1])
    db.execute("UPDATE savedata SET is_broken = 1 WHERE title_id = ? AND dir_name = ?", args[1:])
    db.commit()
elif cmd == "drop":
    drop(*args)
elif cmd == "show":
    show(*args)
elif cmd == "sfo-owner":
    print(sfo_owner(open(args[0], "rb").read()))
