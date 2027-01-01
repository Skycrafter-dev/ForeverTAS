"""Guard every app dropdown, including closed dialogs, against bypassing the tested popup."""
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])
# Remove comments/quoted strings before matching QML blocks. Keep line counts.
lex = re.compile(r"""(?s)/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""")
raw_sites, styled_sites, bypass, unbound = [], [], [], []
for f in sorted(root.rglob("*.qml")):
    txt = lex.sub(lambda m: "\n"*m.group().count("\n") + " ", f.read_text(encoding="utf-8"))
    for m in re.finditer(r"\b(ComboBox|StyledComboBox)\s*\{", txt):
        location = f"{f.relative_to(root)}:{txt.count(chr(10),0,m.start())+1}"
        if m[1] == "ComboBox":
            raw_sites.append((f.relative_to(root).as_posix(), location))
            continue
        styled_sites.append(location)
        depth=1; direct=[]; i=m.end()
        while depth and i<len(txt):
            ch=txt[i]
            if ch=="{":depth+=1
            elif ch=="}":depth-=1
            elif depth==1:direct.append(ch)
            i+=1
        if re.search(r"\b(?:popup|delegate|contentItem|ToolTip\.(?:text|visible))\s*:", "".join(direct)):
            bypass.append(location)
        if re.search(r"\bcurrentIndex\s*:", "".join(direct)):
            unbound.append(location)
assert [p for p,_ in raw_sites]==["settings/StyledComboBox.qml"], raw_sites
assert styled_sites and not bypass, f"Custom dropdowns bypass length/wrapping policy: {bypass}"
# A pick writes currentIndex, which ends a binding on it: the list would stop following its setting.
assert not unbound, f"Bind selectedValue or selectedIndex, not currentIndex: {unbound}"
print(f"{len(styled_sites)} StyledComboBox call sites; only the shared implementation creates a raw ComboBox.")
print(" ".join(styled_sites))
