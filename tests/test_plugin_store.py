#!/usr/bin/env python3
"""Marketplaces and installed plugins, in the real program: added, installed,
updated and removed, and what Claude Code has installed. Repositories are local
ones made here: no network, no key.

  python3 tests/test_plugin_store.py [name...]    FDX=path of another fdx
"""
import hashlib, json, os, subprocess, sys

import test_print_run as base
from test_print_run import check
from test_run_options import write
from test_plugin_parts import ALL, plugin, used


def git(at, *a):
    r = subprocess.run(["git", "-C", at, "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false",
                        "-c", "protocol.file.allow=always", *a], capture_output=True, text=True,
                       env={"PATH": os.environ["PATH"], "HOME": at, "GIT_CONFIG_NOSYSTEM": "1"})
    assert r.returncode == 0, r.stderr
    return r.stdout.strip()


def commit(at):
    if not os.path.isdir(at + "/.git"):
        git(at, "init", "-q", "-b", "main")
        git(at, "config", "uploadpack.allowAnySHA1InWant", "true")
    git(at, "add", "-A")
    git(at, "commit", "-qm", "x")
    return git(at, "rev-parse", "HEAD")


def market(w, at, *entries, name="shop"):
    write(at + "/.claude-plugin/marketplace.json", {"name": name, "owner": {"name": "o"}, "plugins": list(entries)})
    return at


def version(at, v):
    f = at + "/.claude-plugin/plugin.json"
    m = json.load(open(f))
    m["version"] = v
    write(f, m)


def listed(w, *more):
    rc, out, err = w.run("plugin", "list", "--json", *more)
    check(rc == 0, "list", err)
    return {p["id"]: p for p in json.loads(out)}


def settings(path):
    return json.load(open(path)) if os.path.exists(path) else {}


def tree(at):
    h = hashlib.sha256()
    for d, dirs, files in sorted(os.walk(at)):
        for f in sorted(files):
            h.update((d + "/" + f).encode() + open(d + "/" + f, "rb").read())
    return h.hexdigest()


def from_git(w):
    shop = market(w, w.d + "/shop", {"name": "tools", "source": "./plugins/tools", "description": "d"})
    plugin(w, shop + "/plugins/tools")
    commit(shop)
    url = "file://" + shop + "/.git"
    rc, out, err = w.run("plugin", "marketplace", "add", url)
    check(rc == 1 and "Invalid marketplace source" in err, "file:// is no form that one types", rc, out, err)
    git(w.d, "clone", "-q", "--bare", shop, w.d + "/shop.git")
    write(w.home + "/.gitconfig", "[url \"%s/\"]\n\tinsteadOf = https://git.example.invalid/\n" % w.d)
    rc, out, err = w.run("plugin", "marketplace", "add", "https://git.example.invalid/shop.git")
    check(rc == 0 and "Successfully added marketplace: shop" in out, "add", rc, out, err)
    check("shop" in settings(w.home + "/.config/fdx/settings.json")["extraKnownMarketplaces"], "declared in the settings")
    got, err = used(w)
    check(got == set(), "adding a marketplace installs nothing", got)
    rc, out, err = w.run("plugin", "install", "tools@shop")
    check(rc == 0 and "Successfully installed plugin: tools@shop (scope: user)" in out, "install", rc, out, err)
    check("hook SessionStart: " in out and "MCP server db: " in out and "plugin-tool" in out, "it says what runs", out)
    p = listed(w)["tools@shop"]
    check(p["enabled"] and p["version"] == "1.0" and p["installPath"] == w.home + "/.config/fdx/plugins/cache/shop/tools/1.0",
          "the list", p)
    check(not os.path.exists(p["installPath"] + "/.git"), "no .git in the copy")
    got, err = used(w)
    check(got == ALL and err == "", "installed: all of it is used", got ^ ALL, err)
    got, err = used(w, "--bare")
    check(got == set(), "--bare loads no installed plugin", got)
    rc, out, err = w.run("plugin", "install", "tools@shop")
    check(rc == 0 and "already installed" in out, "twice", rc, out, err)
    # a new version upstream
    version(shop + "/plugins/tools", "2.0")
    commit(shop)
    git(shop, "push", "-q", w.d + "/shop.git", "main")
    rc, out, err = w.run("plugin", "update", "tools")
    check(rc == 0 and "updated from 1.0 to 2.0" in out, "update", rc, out, err)
    check(not os.path.exists(p["installPath"]) and listed(w)["tools@shop"]["version"] == "2.0", "the old version is gone")
    rc, out, err = w.run("plugin", "update", "tools")
    check(rc == 0 and "already at the latest version (2.0)" in out, "nothing newer", rc, out, err)
    # off and on
    rc, out, err = w.run("plugin", "disable", "tools")
    check(rc == 0 and "Successfully disabled plugin: tools (scope: user)" in out, "disable", rc, out, err)
    got, err = used(w)
    check(got == set() and not listed(w)["tools@shop"]["enabled"], "disabled", got)
    rc, out, err = w.run("plugin", "disable", "tools")
    check(rc == 1 and "already disabled" in err, "twice", rc, out, err)
    check(w.run("plugin", "enable", "tools@shop")[0] == 0, "enable")
    # away
    data = w.home + "/.config/fdx/plugins/data/tools-shop"
    write(data + "/kept", "x")
    rc, out, err = w.run("plugin", "uninstall", "tools", "--keep-data")
    check(rc == 0 and "Successfully uninstalled plugin: tools" in out and os.path.exists(data + "/kept"), "keep the data", rc, out, err)
    check(listed(w) == {} and "tools@shop" not in settings(w.home + "/.config/fdx/settings.json")["enabledPlugins"], "gone")
    check(w.run("plugin", "install", "tools@shop")[0] == 0, "again")
    rc, out, err = w.run("plugin", "marketplace", "remove", "shop")
    check(rc == 0 and "Also uninstalled 1 plugin" in out and not os.path.exists(data), "the marketplace takes its plugins with it", rc, out, err)
    check(listed(w) == {} and not os.path.exists(w.home + "/.config/fdx/plugins/cache/shop"), "nothing is left")
    check(not os.path.exists(w.home + "/.claude"), "nothing is written to ~/.claude")


def from_a_folder(w):
    own = plugin(w, w.d + "/own")
    sha = commit(own)
    write(w.home + "/.gitconfig", "[url \"%s/\"]\n\tinsteadOf = https://git.example.invalid/\n" % w.d)
    shop = market(w, w.d + "/shop", {"name": "tools", "source": "./tools"}, {"name": "off", "source": "./off", "defaultEnabled": False},
                  {"name": "far", "source": {"source": "url", "url": "https://git.example.invalid/own/.git", "sha": sha}},
                  {"name": "bare", "source": "./bare", "description": "of the entry", "hooks": {"Stop": [{"hooks": [
                      {"type": "command", "command": "true"}]}]}},
                  {"name": "npm", "source": {"source": "npm", "package": "x"}}, {"name": "out", "source": "./../own"},
                  {"name": "link", "source": "./link"})
    plugin(w, shop + "/tools")
    plugin(w, shop + "/off", name="off")
    os.makedirs(shop + "/bare")
    os.symlink(own, shop + "/link")
    rc, out, err = w.run("plugin", "marketplace", "add", "../shop")
    check(rc == 0, "a folder", rc, out, err)
    check(w.run("plugin", "install", "tools", "--scope", "project")[0] == 0, "by its name alone")
    p = listed(w).get("tools@shop")
    check(p is None or not p["enabled"], "for a project that is not trusted: not used", p)
    check(settings(w.proj + "/.fdx/settings.json")["enabledPlugins"] == {"tools@shop": True}, "written for the project")
    w.run("trust", "grant", w.proj)
    p = listed(w)["tools@shop"]
    check(p["enabled"] and p["installPath"] == shop + "/tools" and p["scope"] == "project", "trusted, and used where it is", p)
    rc, out, err = w.run("plugin", "disable", "tools", "--scope", "local")
    check(rc == 0 and not listed(w)["tools@shop"]["enabled"], "off for me", rc, out, err)
    rc, out, err = w.run("plugin", "enable", "tools", "--scope", "user")
    check(rc == 1 and "auto-detect" in err, "a scope that would not count", rc, out, err)
    check(w.run("plugin", "uninstall", "tools")[0] == 1, "not installed for the user")
    check(w.run("plugin", "uninstall", "tools", "--scope", "project")[0] == 0 and os.path.exists(shop + "/tools/note"),
          "the folder of a person's own marketplace stays")
    rc, out, err = w.run("plugin", "install", "off@shop")
    check(rc == 0 and "off until" in out and not listed(w)["off@shop"]["enabled"], "defaultEnabled false", rc, out, err)
    rc, out, err = w.run("plugin", "install", "far@shop")
    p = listed(w).get("far@shop")
    check(rc == 0 and p and p["enabled"], "from a repository of its own, at a commit", rc, out, err, p)
    rc, out, err = w.run("plugin", "install", "bare@shop")
    check(rc == 0 and "hook Stop: true" in out and "bare@shop" in listed(w), "without a manifest: the entry is it", rc, out, err)
    for name, why in (("npm", "npm"), ("out", "not in it"), ("link", "not in it"), ("none", "not found")):
        rc, out, err = w.run("plugin", "install", name + "@shop")
        check(rc == 1 and why in err and name + "@shop" not in listed(w), "refused: " + name, rc, out, err)


def refused(w):
    for source in ("ext::sh -c touch%20made", "--upload-pack=touch made", "https://example.invalid/x.json", "gitlab.example.invalid/x",
                   "-x/y", "../nothing", "a/b#--upload-pack=x", "https://git.example.invalid/x.git#--exec=x", "x"):
        rc, out, err = w.run("plugin", "marketplace", "add", source)
        check(rc in (1, 2) and err, "no source: " + source, rc, out, err)
    check(not os.path.exists(w.proj + "/made"), "nothing ran")
    for name in ("claude-plugins-official", "inline", "../x", "anthropic.official", "Official-Claude"):
        at = market(w, w.d + "/m-" + hashlib.md5(name.encode()).hexdigest(), name=name)
        rc, out, err = w.run("plugin", "marketplace", "add", at)
        check(rc == 1 and err, "no name for a marketplace: " + name, rc, out, err)
    check(json.loads(w.run("plugin", "marketplace", "list", "--json")[1]) == [], "none was added")
    # a record that names a folder of the person is not a reason to empty it
    write(w.d + "/precious/file", "x")
    root = w.home + "/.config/fdx/plugins/"
    for path in (w.d + "/precious", root + "../../../../precious", root + "cache/../../../../../precious"):
        write(root + "installed_plugins.json", {"version": 2, "plugins": {"a@b": [{"scope": "user", "installPath": path}]}})
        w.run("plugin", "uninstall", "a")
        check(os.path.exists(w.d + "/precious/file"), "only fdx's own folder is emptied", path)
    os.makedirs(root + "cache/b", exist_ok=True)
    os.symlink(w.d + "/precious", root + "cache/b/a")
    write(root + "installed_plugins.json", {"version": 2, "plugins": {"a@b": [{"scope": "user", "installPath": root + "cache/b/a"}]}})
    w.run("plugin", "uninstall", "a")
    check(os.path.exists(w.d + "/precious/file"), "nor what a link in it leads to")
    write(w.d + "/precious/a/file", "x")
    os.symlink(w.d + "/precious", root + "cache/c")
    write(root + "installed_plugins.json", {"version": 2, "plugins": {"a@c": [{"scope": "user", "installPath": root + "cache/c/a"}]}})
    w.run("plugin", "uninstall", "a")
    check(os.path.exists(w.d + "/precious/a/file"), "nor through one on the way")


def of_claude_code(w):
    theirs = plugin(w, w.home + "/.claude/plugins/cache/shop/tools/1.0")
    write(w.home + "/.claude/plugins/installed_plugins.json", {"version": 2, "plugins": {"tools@shop": [
        {"scope": "user", "installPath": theirs, "version": "1.0"}]}})
    write(w.home + "/.claude/settings.json", {"enabledPlugins": {"tools@shop": True}})
    before = tree(w.home + "/.claude")
    got, err = used(w)
    check(got == set() and "installed in Claude Code: tools@shop" in err, "not used, and named", got, err)
    p = listed(w)["tools@shop"]
    check(not p["enabled"] and "not used" in p["reason"] and p["installedBy"] == "claude", "the list", p)
    rc, out, err = w.run("plugin", "enable", "tools@shop")
    check(rc == 0 and "1 hook, 1 MCP server" in out, "a yes says to what", rc, out, err)
    got, err = used(w)
    check(got == ALL and err == "", "after a yes", got ^ ALL, err)
    write(theirs + "/hook.sh", open(theirs + "/hook.sh").read().replace("echo", "echo "))
    got, err = used(w)
    check(got == set() and "tools@shop" in err, "with other files the yes is over", got, err)
    write(theirs + "/hook.sh", open(theirs + "/hook.sh").read().replace("echo ", "echo", 1))
    check(tree(w.home + "/.claude") == before, "fdx wrote nothing there")
    got, err = used(w)
    check(got == ALL, "the same files as at the yes", got ^ ALL, err)
    check(w.run("plugin", "disable", "tools@shop")[0] == 0, "a no")
    got, err = used(w)
    check(got == set() and err == "", "after a no: not used, and not named again", got, err)
    write(w.home + "/.claude/settings.json", {"enabledPlugins": {"tools@shop": False}})
    rc, out, err = w.run("plugin", "enable", "tools@shop")
    check(rc == 1 and "disabled in Claude Code" in err, "off there: off here", rc, out, err)


base.TESTS = [from_git, from_a_folder, refused, of_claude_code]

if __name__ == "__main__":
    sys.exit(base.main())
