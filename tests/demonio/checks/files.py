"""Los archivos de las carpetas compartidas (daemon.files, kintsugictl access share): hacen falta la
carpeta compartida, el permiso del módulo y el de quien lo llama; y de ahí no se sale.

uso: files.py kintsugictl kintsugid kintsugi-installer kintsugid_two_users
"""
import base64, hashlib, json, os, subprocess, time
from access import enter, token
from harness import main, until
from pairing import start

SHARE = """!# module
!# export files, twice
!# permission shares.read "*"
!# permission shares.write "*"
!# import "daemon"
function files(order) { return daemon.files(order); }
"""
WEAK = """!# module
!# export files
!# import "daemon"
function files(order) { return daemon.files(order); }
"""


def run(daemon, checks, options):
    daemon.kintsugid = options[0]
    home = os.path.join(os.path.realpath(daemon.work), "home")
    docs, notes, private = (os.path.join(home, n) for n in ("docs", "notes", "private"))
    for d in (os.path.join(docs, "deep"), os.path.join(docs, ".secret"), notes, private):
        os.makedirs(d)
    put = lambda path, text: open(path, "w").write(text)
    put(os.path.join(docs, "a.txt"), "one")
    put(os.path.join(docs, "deep", "b.txt"), "two")
    put(os.path.join(docs, ".secret", "key"), "key")
    put(os.path.join(private, "mine"), "mine")
    os.symlink(private, os.path.join(docs, "away"))
    access = lambda *a: daemon.run("access", *a, "--yes")

    # --- compartir: antes de arrancar, para que se pueda escribir
    code, out = access("share", docs, "--write")
    checks("share", code == 0 and "restart the daemon" in out, out)
    checks("share only to look", access("share", notes)[0] == 0)
    for bad in ("/", "/etc", "/etc/ssl", "/usr/share", "/proc", "/var", daemon.data, home + "/nothing"):
        code, out = access("share", bad)
        checks("cannot share " + bad.replace(daemon.work, ""), code == 1 and "Sanitizer" not in out, out)
    checks("a relative link is its real folder", access("share", os.path.join(docs, "away"))[0] == 0
           and private in daemon.run("access", "list")[1] and access("unshare", private)[0] == 0)
    checks("unshare what is not", access("unshare", private)[0] == 1)

    daemon.write("share.pz", SHARE.replace(", twice", ""))
    daemon.write("weak.pz", WEAK)
    start(daemon)
    code, out = daemon.install("share", "weak") or (0, "")
    until(lambda: daemon.state_of("share") == daemon.state_of("weak") == "serving")
    audit = os.path.join(daemon.data, "audit.log")
    entries = lambda: [json.loads(l) for l in open(audit)] if os.path.exists(audit) else []

    def via(connection, module="share"):
        def ask(op, path=None, **more):
            order = dict(more, op=op, **({"path": path} if path else {}))
            r = connection.ask(f"module_call {module} files {json.dumps([order], ensure_ascii=False)}")
            return r["value"] if r.get("ok") else r
        return ask

    # --- quién puede
    laptop, _ = enter(daemon, token(daemon, "laptop", "--allow", "modules.use *"))
    ask, weak = via(laptop), via(laptop, "weak")
    r = ask("list", docs)
    checks("without shares.read it sees nothing", not r["ok"] and "laptop has no permission" in r["error"] and "shares.read" in r["error"], r)
    checks("nor which folders there are", ask("folders") == {"ok": True, "value": []})
    access("allow", "laptop", f"shares.read {docs}", f"shares.write {docs}/deep")
    checks("the folders it can see", ask("folders")["value"] == [{"path": docs, "write": False, "hidden": False}], ask("folders"))
    r = ask("list", docs)
    checks("list", r["ok"] and [i["name"] for i in r["value"]["items"]] == ["a.txt", "away", "deep"] and r["value"]["next"] is None, r)
    checks("read", base64.b64decode(ask("read", docs + "/a.txt")["value"]["data"]) == b"one")
    r = weak("read", docs + "/a.txt")
    checks("a module without the permission is of no use", not r["ok"] and "weak has no permission" in r["error"], r)
    checks("not another folder", not ask("list", notes)["ok"] and not ask("list", private)["ok"] and not ask("list", home)["ok"])
    checks("nor one whose name begins the same", not ask("info", docs + "2")["ok"])
    checks("only writes where it can", not ask("make_dir", docs + "/x")["ok"] and ask("make_dir", docs + "/deep/x")["ok"])
    checks("moving needs both", not ask("move", docs + "/a.txt", to=docs + "/deep/a.txt")["ok"] and not ask("move", docs + "/deep/b.txt", to=docs + "/b.txt")["ok"])
    access("allow", "laptop", "shares.read *", "shares.write *")
    checks("everything is only what is shared", len(ask("folders")["value"]) == 2 and ask("list", notes)["ok"]
           and not ask("list", private)["ok"] and not ask("read", "/etc/passwd")["ok"])
    checks("shared only to look", "only to look" in ask("make_dir", notes + "/x")["error"])

    # --- no se sale
    for bad in ("/../private/mine", "/away/mine", "/deep/../../private/mine", "/.secret/key", "/deep/..", "//a.txt", "/./a.txt"):
        r = [ask(op, docs + bad)["ok"] for op in ("read", "info", "list", "make_dir", "remove")]
        checks("outside: " + bad, not any(r), r)
    checks("nothing outside changed", os.listdir(private) == ["mine"])
    for bad in ({}, {"op": "fly"}, {"op": "read"}, {"op": "read", "path": 7}, {"op": "read", "path": docs + "/a.txt", "from": -1},
                {"op": "write", "path": docs + "/z", "data": "no!"}, {"op": "finish", "path": docs + "/z", "part": "../../x"}):
        r = laptop.ask(f"module_call share files {json.dumps([bad])}")
        checks(f"wrong: {json.dumps(bad)[:40]}", r["ok"] and r["value"]["ok"] is False, r)

    # --- un archivo grande, ida y vuelta
    data, path, part, at = os.urandom(3_000_001), docs + "/deep/big ñ.bin", "", 0
    ok = True
    while at < len(data) and ok:
        r = ask("write", path, part=part, **{"from": at}, data=base64.b64encode(data[at:at + 45000]).decode())
        ok, part, at = r["ok"], r.get("value", ""), at + 45000
    checks("write in pieces", ok and not os.path.exists(path), r)
    r = ask("finish", path, part=part)
    checks("finish", r["ok"] and open(path, "rb").read() == data, r)
    back, r = b"", {"value": {"end": False}}
    while not r["value"]["end"]:
        r = ask("read", path, **{"from": len(back)})
        back += base64.b64decode(r["value"]["data"])
    checks("and back", hashlib.sha256(back).digest() == hashlib.sha256(data).digest())
    r = ask("copy", path, to=docs + "/deep/copy")
    checks("copy there", r["ok"] and r["value"]["done"] and ask("finish", docs + "/deep/copy", part=r["value"]["part"])["ok"]
           and open(docs + "/deep/copy", "rb").read() == data, r)
    checks("copy asks for both", not ask("copy", path, to=notes + "/x")["ok"] and not ask("copy", private + "/mine", to=docs + "/x")["ok"])
    checks("move", ask("move", path, to=docs + "/big.bin")["ok"] and os.path.getsize(docs + "/big.bin") == len(data))
    checks("remove", ask("remove", docs + "/deep")["value"] == {"more": False} and not os.path.exists(docs + "/deep"))
    checks("what changes is written, and what is denied", until(lambda: {("files.move", True), ("files.remove", True), ("shares.read", False)} <=
           {(e["action"], e["done"]) for e in entries() if e["who"] == "remote.laptop" and e["through"] in ("share", "weak")}, 10))
    checks("the content is not", base64.b64encode(data[:32]).decode()[:20] not in open(audit).read())

    # --- deja de compartirse, y vale al momento
    checks("unshare", access("unshare", docs)[0] == 0 and until(lambda: not ask("list", docs)["ok"], 5) and "not shared" in ask("list", docs)["error"])
    os.rename(notes, notes + "2")
    os.symlink(private, notes)
    checks("a shared folder that becomes a link", not ask("read", notes + "/mine")["ok"] and not ask("list", notes)["ok"])
    os.unlink(notes)
    checks("one that is gone can be unshared", access("unshare", notes)[0] == 0)

    acl(daemon, checks, options)


# Con el usuario de otro: un espacio de usuarios propio, donde se es root sin serlo. 1000: el dueño;
# 2000: el del demonio.
ACL = r"""
set -e
cd "$1"; mkdir -p top/ana/docs/in; echo hi > top/ana/docs/in/f; mkdir data
chown -R 1000:1000 top/ana; chmod 700 top/ana; chmod -R go= top/ana/docs; chmod 711 . top; chmod 755 data
as() { setpriv --reuid "$1" --regid "$1" --clear-groups sh -c "$2"; }
installer() { KINTSUGI_TEST_USER=2000 "$INSTALLER" --data "$PWD/data" "$@"; }
here=$PWD/top/ana
as 2000 "cat $here/docs/in/f" 2>/dev/null && echo "already open"
ln -s /etc "$here/docs/etc"; before=$(getfacl -cp /etc)
installer access-share 0 "$here/docs" read visible > /dev/null
as 2000 "cat $here/docs/in/f" && echo "reads"
as 2000 "echo x > $here/docs/in/g" 2>/dev/null || echo "does not write"
as 2000 "ls $here" 2>/dev/null || echo "does not list above"
[ "$before" = "$(getfacl -cp /etc)" ] && echo "the link is not followed"
installer access-share 1 "$here/docs" write visible > /dev/null
as 2000 "echo x > $here/docs/in/g; mkdir $here/docs/new; echo y > $here/docs/new/h" && as 1000 "echo z >> $here/docs/new/h" && echo "both write"
[ "$(stat -c %u:%g "$here/docs")" = 1000:1000 ] && echo "same owner"
installer access-share 2 "$here/docs" write visible > /dev/null && echo "again"
installer access-unshare 3 "$here/docs" > /dev/null
as 2000 "cat $here/docs/in/f" 2>/dev/null || echo "closed"
mkdir top/root; chmod 700 top/root
installer access-share 4 "$PWD/top/root" read visible 2>&1 | grep -o "belongs to root"
"""


def acl(daemon, checks, options):
    work = os.path.join(daemon.work, "acl")
    os.mkdir(work)
    if subprocess.run(["unshare", "--map-root-user", "--map-auto", "true"], capture_output=True).returncode != 0:
        print("  --   no user namespaces here: the ACL is not tried")
        return
    os.chmod(daemon.work, 0o711)
    r = subprocess.run(["unshare", "--map-root-user", "--map-auto", "sh", "-c", ACL, "sh", work], capture_output=True, text=True,
                       env=dict(daemon.env, INSTALLER=daemon.env["KINTSUGI_INSTALLER"]))
    checks("ACL with two users", r.returncode == 0 and r.stdout.split("\n") == ["hi", "reads", "does not write", "does not list above",
           "the link is not followed", "both write", "same owner", "again", "closed", "belongs to root", ""], r.stdout + r.stderr)
    subprocess.run(["unshare", "--map-root-user", "--map-auto", "rm", "-rf", "--", work])


if __name__ == "__main__":
    main("files", run)
