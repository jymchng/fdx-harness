#!/usr/bin/env python3
"""Output styles with `fdx -p`: the built-in ones, files of the person and of a
project, trust, and that a style reaches the model once and only the main agent.
The stand-in model and the folders come from test_print_run.py: no network, no
key.

  python3 tests/test_output_styles.py [name...]    FDX=path of another fdx
"""
import json, os, sys

import test_print_run as base
from test_print_run import check, seen
from test_run_options import ask, system, write

NOTE = "Output style: "


def talk(req=None):
    return json.dumps((req or seen[-1])["messages"][1:], ensure_ascii=False)


def choose(w, name, where=None):
    write((where or w.home + "/.claude/settings.json"), {"outputStyle": name})


def style(w, name, body="STYLE-TEXT", front="", home=False, folder=".claude"):
    write((w.home if home else w.proj) + "/" + folder + "/output-styles/" + name + ".md",
          ("---\n" + front + "---\n" if front else "") + body + "\n")


def loud(w, *args):
    """stderr of one answer"""
    rc, out, err = w.run("-p", *args)
    check(rc == 0, "an answer", rc, out, err)
    return err


def built_in(w):
    ask(w, "hi")
    plain = system()
    check(NOTE not in talk() and "software tasks" in plain and "# Answers" in plain, "none by default", talk()[:300])
    for name, needle in (("Proactive", "routine questions"), ("Concise", "first sentence"), ("Explanatory", "★ Insight"),
                         ("Learning", "TODO(human)")):
        choose(w, name)
        ask(w, "hi")
        check(NOTE + name in talk() and needle in talk(), name, talk()[:400])
        check(system() == plain, "the system prompt stays as it is", name)
    choose(w, "default")
    ask(w, "hi")
    check(NOTE not in talk(), "default sends nothing")
    choose(w, "Explanatory")
    ask(w, "hi", "--settings", json.dumps({"outputStyle": "concise"}))
    check(NOTE + "Concise" in talk() and "Explanatory" not in talk(), "--settings wins", talk()[:300])
    choose(w, "Nothing")
    err = loud(w, "hi")
    check("there is no output style 'Nothing': the default counts" in err and NOTE not in talk(), "an unknown one is said", err)


def places(w):
    style(w, "mine", "HOME-TEXT", home=True)
    choose(w, "mine")
    ask(w, "hi")
    check(NOTE + "mine" in talk() and "HOME-TEXT" in talk(), "the file name is its name", talk()[:300])
    check("software tasks" not in system() and "# Answers" not in system() and "# Tools" in system(),
          "without fdx's instructions for software work", system()[:300])
    style(w, "mine", "KEEP-TEXT", "name: Diagrams first\nkeep-coding-instructions: true\n", home=True)
    choose(w, "Diagrams first")
    ask(w, "hi")
    check("KEEP-TEXT" in talk() and "software tasks" in system() and "# Answers" in system(), "keep-coding-instructions")
    style(w, "open", "---\nname: x\nOPEN-TEXT", home=True)
    choose(w, "open")
    ask(w, "hi")
    check("OPEN-TEXT" in talk(), "a header that is not closed: the file name", talk()[:300])
    ask(w, "hi", "--bare", "--settings", json.dumps({"outputStyle": "open"}))
    check("OPEN-TEXT" not in talk(), "--bare reads no files")
    ask(w, "hi", "--system-prompt", "ONLY-THIS")
    check(system().startswith("ONLY-THIS") and "OPEN-TEXT" in talk(), "with a system prompt of one's own")


def trusted(w):
    """A style file of a project waits for the person's yes."""
    style(w, "house", "PROJECT-TEXT", "name: house\n")
    write(w.proj + "/.claude/settings.json", {"outputStyle": "house"})
    err = loud(w, "hi")
    lines = [l for l in err.splitlines() if "output style" in l]
    check("PROJECT-TEXT" not in talk() and NOTE not in talk(), "nobody decided: not used", talk()[:300])
    check(len(lines) == 1 and "'house'" in lines[0] and "fdx trust grant" in lines[0], "and one line says so", err)
    style(w, "house", "OWN-TEXT", home=True)
    err = loud(w, "hi")
    check("OWN-TEXT" in talk() and "PROJECT-TEXT" not in talk() and "outside it counts" in err, "the person's own counts", err)
    write(w.proj + "/.claude/settings.json", {"outputStyle": "Concise"})
    err = loud(w, "hi")
    check(NOTE + "Concise" in talk() and "output style" not in err, "the setting itself counts with a built-in one", err)
    check(w.run("trust", "grant", w.proj)[0] == 0, "trust")
    write(w.proj + "/.claude/settings.json", {"outputStyle": "house"})
    err = loud(w, "hi")
    check("PROJECT-TEXT" in talk() and "output style" not in err, "trusted: the project's counts", err)
    write(w.home + "/.config/fdx/trust.json", {"version": 1, "trusted": [os.path.realpath(w.proj)]})
    err = loud(w, "hi")
    check("OWN-TEXT" in talk() and "is not used" in err and "used from this project" not in err,
          "a yes from before fdx read .claude/ does not cover it", err)
    style(w, "house", "NEARER-TEXT", folder=".fdx")
    ask(w, "hi")
    check("NEARER-TEXT" in talk(), "fdx's own folder first, and that yes covers it")


def once(w):
    """The note stays where it is in the conversation, and only there."""
    choose(w, "Concise")
    sid = ask(w, "one")["session_id"]
    ask(w, "two", "-r", sid)
    check(talk().count(NOTE) == 1, "one note after a restart", talk())
    ask(w, 'call: Agent {"description":"look","prompt":"look around","subagent_type":"researcher"}',
        "--permission-mode", "bypassPermissions")
    subs = [q for q in seen[-6:] if "look around" in talk(q) and "call: Agent" not in talk(q)]
    check(subs and NOTE not in talk(subs[-1]), "a subagent has none", subs and talk(subs[-1])[:300])


def told(w):
    choose(w, "Concise")
    rc, out, err = w.run("-p", "hi", "--output-format", "stream-json", "--verbose")
    init = [json.loads(l) for l in out.splitlines() if '"init"' in l]
    check(init and init[0].get("output_style") == "Concise", "stream-json names it", out[:400], err)
    style(w, "open", "---\nname: x\nOPEN-TEXT", home=True)
    style(w, "default", "X", home=True)
    out = w.run("doctor")[1]
    check("output styles: open (user)" in out and "front matter is not closed" in out and "stands for no style" in out,
          "fdx doctor lists the files and what is wrong", out)


base.TESTS = [built_in, places, trusted, once, told]

if __name__ == "__main__":
    sys.exit(base.main())
