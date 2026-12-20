"""Enforce common native control types in all shipped QML, even closed dialogs.
A property called themedControl or a one-off palette cannot satisfy this test.
Only the root of the corresponding shared component may instantiate Qt's stock
primitive, including QtQuick.Controls/QtQuick.Templates import aliases.
"""
from pathlib import Path
import re,sys
xml=Path(sys.argv[1])
owners=dict(Button={"ThemedButton.qml","ThemedIconButton.qml"},
    RadioButton={"ThemedRadioButton.qml"},CheckBox={"ThemedCheckBox.qml"},
    ComboBox={"settings/StyledComboBox.qml"},Slider={"ThemedSlider.qml"},
    SpinBox={"ThemedSpinBox.qml"},TextArea={"ThemedTextArea.qml"},
    TextField={"ThemedTextField.qml"},Switch={"ThemedSwitch.qml"},
    MenuItem={"ThemedMenuItem.qml"},TabButton={"ThemedTabButton.qml"},
    ItemDelegate={"ThemedItemDelegate.qml"},ToolButton=set(),AbstractButton=set(),
    RoundButton=set(),CheckDelegate=set(),RadioDelegate=set(),RangeSlider=set())
quoted=re.compile(r"""(?s)/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""")
declaration=re.compile(r"(?<![\w.])(?:(?:\w+)\.)*("+"|".join(owners)+r")\s*\{")
root=re.compile(r"^\s*(?:(?:\w+)\.)*(\w+)\s*\{",re.M)
shared=re.compile(r"\b(?:Themed(?:Button|IconButton|ToolButton|CheckBox|RadioButton|Slider|SpinBox|TextField|TextArea|Switch|TabButton|ItemDelegate|MenuItem)|StyledComboBox)\s*\{")
seen={};bad=[];n=0
for f in sorted(xml.rglob("*.qml")):
    rel=f.relative_to(xml).as_posix()
    s=quoted.sub(lambda m:" "+ "\n"*m.group().count("\n"),f.read_text(encoding="utf-8"))
    first=root.search(s);n+=len(shared.findall(s))
    for m in declaration.finditer(s):
        kind=m[1]
        if rel not in owners[kind] or not first or m.end()!=first.end():
            bad.append(f"{rel}:{s.count(chr(10),0,m.start())+1} {kind}")
        else:seen.setdefault(kind,set()).add(rel)
for k,required in owners.items():
    if seen.get(k,set())!=required:bad.append(f"{k}: expected shared component roots {sorted(required)}")
if bad:
    print("Stock Qt controls bypass the common theme:\n"+"\n".join(bad));sys.exit(1)
print(f"{n} shared-control call sites; all {sum(map(len,owners.values()))} primitive roots are owned.")
