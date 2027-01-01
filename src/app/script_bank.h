#ifndef FOREVERTAS_APP_SCRIPT_BANK_H
#define FOREVERTAS_APP_SCRIPT_BANK_H

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

namespace forevertas::app {

// Saved custom targets and conditions (QML: ScriptBank), kept for every map:
// a name, its script, and which of the script's `let` values show as inputs
// ({name, as: "field", "slider" or "trigger" (one of the map's boxes and
// shapes), min, max, unit}); the other lets stay in the script.
//
// The script is what searches run: a saved target is the Custom target's
// script with `#: Name` as its first line; a saved condition is a block of
// the conditions, from `#: Name` to a line `#:` (both comments). Their
// inputs only rewrite the block's let lines, so share codes, other machines
// and History carry them as they are.
class ScriptBank : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList targets READ targets NOTIFY changed)
    Q_PROPERTY(QVariantList conditions READ conditions NOTIFY changed)
    // The custom targets that come with the app (evaluators/built_in_targets.h):
    // [{name, description, icon, script, kinds: [{label, value}]}], a kind's value
    // being the name in its script's `#: Name` line, `script` the first kind's.
    Q_PROPERTY(QVariantList builtInTargets READ builtInTargets CONSTANT)

public:
    static ScriptBank &Instance();

    QVariantList targets() const { return items(QStringLiteral("target")); }
    QVariantList conditions() const { return items(QStringLiteral("condition")); }
    QVariantList builtInTargets() const;
    // {kind, name, script, inputs}, or empty when there is none of that name.
    // One that comes with the app also has {builtIn: its target's name,
    // description, kinds}; its inputs have a {label}.
    Q_INVOKABLE QVariantMap item(const QString &kind, const QString &name) const;
    // The Custom target `script` is the built-in `target`: the id of its kind
    // ("forwards"), else "" (also for one the user saved under that name).
    QString builtInKindId(const QString &script, const QString &target) const;
    // `script` as the built-in kind `name` writes it, its inputs' values kept.
    Q_INVOKABLE QString withBuiltInKind(const QString &script, const QString &name) const;
    // Saved under its kind and name (replacing one of the same name). A
    // built-in target's name stays its own: nothing is saved under it.
    Q_INVOKABLE void save(const QString &kind, const QString &name, const QString &script, const QVariantList &inputs);
    Q_INVOKABLE void remove(const QString &kind, const QString &name);

    // The script's let lines: [{name, value, line}].
    Q_INVOKABLE QVariantList lets(const QString &script) const;
    // A saved item's inputs with their values in `script` (the last let of
    // each name in lines [fromLine, toLine]; 0 = to the end), its others
    // left out: [{name, as, min, max, unit, value}].
    Q_INVOKABLE QVariantList inputValues(const QString &script, const QVariantList &inputs, int fromLine = 1,
                                         int toLine = 0) const;
    Q_INVOKABLE QString setLet(const QString &script, const QString &name, const QString &value, int fromLine = 1,
                               int toLine = 0) const;
    // The rows of the "Save as" form, one per let: {name, value, as, min,
    // max, unit}, as `inputs` had them ("script" for a let shown nowhere),
    // and {named}: its value is a name, so it can be a trigger's.
    Q_INVOKABLE QVariantList draftInputs(const QString &script, const QVariantList &inputs) const;
    // `draft` with row `index`'s `key` set to `value`.
    Q_INVOKABLE QVariantList withDraft(const QVariantList &draft, int index, const QString &key,
                                       const QVariant &value) const;
    // The draft's rows shown as inputs, as saved.
    Q_INVOKABLE QVariantList inputsOf(const QVariantList &draft) const;

    // A saved target's name (its script's first line `#: Name`), or "".
    Q_INVOKABLE QString headerName(const QString &script) const;
    // The script with `#: name` as its first line (replacing one there).
    Q_INVOKABLE QString withHeader(const QString &script, const QString &name) const;
    // The saved conditions in a condition script: [{name, fromLine, toLine}]
    // (the lines inside the block).
    Q_INVOKABLE QVariantList blocks(const QString &script) const;
    // A saved condition added at the end, or a block taken out.
    Q_INVOKABLE QString withBlock(const QString &script, const QString &name, const QString &body) const;
    Q_INVOKABLE QString withoutBlock(const QString &script, int fromLine, int toLine) const;
    // Forget a saved name without losing any of the current rule lines, including
    // locally adjusted inputs. Other blocks (including adjacent ones) are unchanged.
    Q_INVOKABLE QString detachBlocks(const QString &script, const QString &name) const;
    // Marker lines describe local block membership, not condition instructions.
    Q_INVOKABLE QString conditionBody(const QString &script) const;

signals:
    void changed();

private:
    ScriptBank();
    QVariantList items(const QString &kind) const;
    void store();

    QVariantList items_;
};

}  // namespace forevertas::app

#endif
