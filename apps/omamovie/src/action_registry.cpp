#include "action_registry.hpp"

#include <QKeySequence>
#include <QMetaProperty>
#include <QSettings>
#include <QStringList>
#include <QVariantMap>

#include <algorithm>
#include <limits>
#include <utility>

namespace {

constexpr auto kGroup = "shortcuts";
constexpr auto kPreset = "preset/active";

// One canonical spelling, so "ctrl+b" and "Ctrl+B" are the same shortcut and conflicts compare
// equal. An empty result for non-empty input means Qt could not parse it.
QString canonical(const QString& keys) {
    return QKeySequence(keys).toString(QKeySequence::PortableText);
}

// 0: a word of `text` starts with `word`; 1: `text` contains it; 2: its letters appear in
// order; -1: no match. Both are lower case.
int rank(const QString& text, const QString& word) {
    const auto at = text.indexOf(word);
    if (at >= 0) {
        for (auto i = at; i >= 0; i = text.indexOf(word, i + 1)) {
            if (i == 0 || !text[i - 1].isLetterOrNumber()) return 0;
        }
        return 1;
    }
    qsizetype next = 0;
    for (const QChar c : word) {
        next = text.indexOf(c, next);
        if (next < 0) return -1;
        ++next;
    }
    return 2;
}

} // namespace

ActionRegistry::ActionRegistry(QString settings_file, QObject* parent)
    : QObject(parent), settings_file_(std::move(settings_file)) {}

void ActionRegistry::attach(QObject* registry) {
    entries_.clear();
    recent_.clear();
    if (registry == nullptr) return;
    const QMetaObject* meta = registry->metaObject();
    for (int i = meta->propertyOffset(); i < meta->propertyCount(); ++i) {
        auto* action = meta->property(i).read(registry).value<QObject*>();
        // An OmaAction is the only kind of object in the registry with a string `keys`.
        if (action == nullptr || action->property("keys").metaType().id() != QMetaType::QString) {
            continue;
        }
        const QString declared = action->property("keys").toString();
        Entry entry{.id = QString::fromLatin1(meta->property(i).name()), .action = action,
                    .declared = declared, .defaults = declared, .taken_by = {}};
        action->setProperty("omaActionId", entry.id);
        QObject::connect(action, SIGNAL(triggered(QObject*)), this, SLOT(recordTriggered()));
        entries_.push_back(std::move(entry));
    }
    // A saved preset that no longer exists, or no longer fits the actions, falls back to the
    // declared keys; the saved choice is left for a version that has it.
    preset_ = QSettings(settings_file_, QSettings::IniFormat).value(QLatin1String(kPreset)).toString();
    if (!presets_.contains(preset_) || !resolveDefaults(presets_.value(preset_)).isEmpty()) {
        preset_.clear();
        resolveDefaults({});
    }
    resolveKeys();
    emit attached();
    emit changed();
}

QList<QObject*> ActionRegistry::actions() const {
    QList<QObject*> list;
    list.reserve(static_cast<qsizetype>(entries_.size()));
    for (const Entry& entry : entries_) {
        if (entry.action) list.append(entry.action.data());
    }
    return list;
}

ActionRegistry::Entry* ActionRegistry::find(const QString& id) {
    const auto it = std::ranges::find(entries_, id, &Entry::id);
    return it == entries_.end() || !it->action ? nullptr : &*it;
}

void ActionRegistry::apply(Entry& entry, const QString& keys) {
    if (entry.action) entry.action->setProperty("keys", keys);
}

void ActionRegistry::addPreset(const QString& name, Preset keys) {
    presets_.insert(name, std::move(keys));
}

QString ActionRegistry::preset() const { return preset_; }

QString ActionRegistry::resolveDefaults(const Preset& preset) {
    for (auto it = preset.cbegin(); it != preset.cend(); ++it) {
        if (find(it.key()) == nullptr) return QStringLiteral("Unknown action “%1”").arg(it.key());
        if (!it.value().isEmpty() && canonical(it.value()).isEmpty())
            return QStringLiteral("Not a valid shortcut: “%1”").arg(it.value());
    }
    QStringList claimed;
    for (auto it = preset.cbegin(); it != preset.cend(); ++it) {
        const QString keys = canonical(it.value());
        if (keys.isEmpty()) continue;
        if (claimed.contains(keys)) return QStringLiteral("The preset uses %1 twice").arg(keys);
        claimed.append(keys);
    }
    for (Entry& entry : entries_) {
        const auto named = preset.constFind(entry.id);
        if (named != preset.cend()) {
            entry.defaults = canonical(named.value());
        } else {
            // Unnamed actions may share a declared key (never enabled together).
            entry.defaults = claimed.contains(canonical(entry.declared)) ? QString() : entry.declared;
        }
    }
    return {};
}

void ActionRegistry::resolveKeys() {
    const QSettings settings(settings_file_, QSettings::IniFormat);
    const auto saved = [](const Entry& entry) {
        return QStringLiteral("%1/%2").arg(QLatin1String(kGroup), entry.id);
    };
    QHash<QString, QString> overridden; // canonical keys → text of the action that holds them
    for (const Entry& entry : entries_) {
        if (!entry.action || !settings.contains(saved(entry))) continue;
        const QString keys = canonical(settings.value(saved(entry)).toString());
        if (!keys.isEmpty()) overridden.insert(keys, entry.action->property("text").toString());
    }
    for (Entry& entry : entries_) {
        entry.taken_by.clear();
        if (settings.contains(saved(entry))) {
            apply(entry, settings.value(saved(entry)).toString());
            continue;
        }
        entry.taken_by = overridden.value(canonical(entry.defaults));
        apply(entry, entry.taken_by.isEmpty() ? entry.defaults : QString());
    }
}

QString ActionRegistry::setPreset(const QString& name) {
    if (!name.isEmpty() && !presets_.contains(name)) return QStringLiteral("Unknown preset");
    // resolveDefaults() changes nothing when it refuses.
    if (const QString why = resolveDefaults(presets_.value(name)); !why.isEmpty()) return why;
    preset_ = name;
    {
        QSettings settings(settings_file_, QSettings::IniFormat);
        if (name.isEmpty()) {
            settings.remove(QLatin1String(kPreset));
        } else {
            settings.setValue(QLatin1String(kPreset), name);
        }
    }
    resolveKeys();
    emit changed();
    return {};
}

QString ActionRegistry::remap(const QString& id, const QString& keys) {
    Entry* entry = find(id);
    if (entry == nullptr) return QStringLiteral("Unknown action");
    const QString wanted = canonical(keys);
    if (!keys.trimmed().isEmpty() && wanted.isEmpty()) return QStringLiteral("Not a valid shortcut");
    if (!wanted.isEmpty()) {
        for (const Entry& other : entries_) {
            if (&other == entry || !other.action) continue;
            if (canonical(other.action->property("keys").toString()) == wanted) {
                return QStringLiteral("Already used by “%1”").arg(other.action->property("text").toString());
            }
        }
    }
    {
        QSettings settings(settings_file_, QSettings::IniFormat);
        const QString key = QStringLiteral("%1/%2").arg(QLatin1String(kGroup), id);
        if (wanted == canonical(entry->defaults)) {
            settings.remove(key);
        } else {
            settings.setValue(key, wanted);
        }
    }
    resolveKeys();
    emit changed();
    return {};
}

void ActionRegistry::reset(const QString& id) {
    Entry* entry = find(id);
    if (entry == nullptr) return;
    QSettings(settings_file_, QSettings::IniFormat)
        .remove(QStringLiteral("%1/%2").arg(QLatin1String(kGroup), id));
    resolveKeys();
    emit changed();
}

void ActionRegistry::resetAll() {
    QSettings(settings_file_, QSettings::IniFormat).remove(QLatin1String(kGroup));
    resolveKeys();
    emit changed();
}

QVariantList ActionRegistry::search(const QString& query) const {
    // A leading colon is the palette's command notation, not part of an action name.
    const QString command = query.trimmed().startsWith(QLatin1Char(':')) ? query.trimmed().mid(1) : query;
    const QStringList words = command.toLower().replace(QLatin1Char('-'), QLatin1Char(' '))
                                  .split(QLatin1Char(' '), Qt::SkipEmptyParts);
    struct Hit {
        int score;
        const Entry* entry;
        QString text;
    };
    std::vector<Hit> hits;
    hits.reserve(entries_.size());
    for (const Entry& entry : entries_) {
        if (!entry.action) continue;
        QString text = entry.action->property("text").toString();
        const QString name = text.toLower();
        const QString id = entry.id.toLower();
        int score = 0;
        for (const QString& word : words) {
            const int by_name = rank(name, word);
            const int by_id = rank(id, word);
            const int best = by_name < 0 ? by_id : by_id < 0 ? by_name : std::min(by_name, by_id);
            if (best < 0) {
                score = std::numeric_limits<int>::max();
                break;
            }
            score += best;
        }
        if (score != std::numeric_limits<int>::max()) hits.push_back({score, &entry, std::move(text)});
    }
    std::ranges::stable_sort(hits, [this, &words](const Hit& a, const Hit& b) {
        if (a.score != b.score) return a.score < b.score;
        if (words.isEmpty()) {
            const qsizetype a_recent = recent_.indexOf(a.entry->id);
            const qsizetype b_recent = recent_.indexOf(b.entry->id);
            if (a_recent != b_recent) {
                if (a_recent < 0) return false;
                if (b_recent < 0) return true;
                return a_recent < b_recent;
            }
        }
        return a.text.localeAwareCompare(b.text) < 0;
    });
    QVariantList rows;
    rows.reserve(static_cast<qsizetype>(hits.size()));
    for (const Hit& hit : hits) {
        rows.append(QVariantMap{{QStringLiteral("id"), hit.entry->id},
                                {QStringLiteral("text"), hit.text},
                                {QStringLiteral("keys"), hit.entry->action->property("keys")},
                                {QStringLiteral("defaultKeys"), hit.entry->defaults},
                                {QStringLiteral("takenBy"), hit.entry->taken_by},
                                {QStringLiteral("enabled"), hit.entry->action->property("enabled")}});
    }
    return rows;
}

void ActionRegistry::recordTriggered() {
    const QObject* action = sender();
    if (action == nullptr) return;
    const QString id = action->property("omaActionId").toString();
    if (id.isEmpty()) return;
    recent_.removeAll(id);
    recent_.prepend(id);
    while (recent_.size() > 8) recent_.removeLast();
}

QString ActionRegistry::sequenceOf(int key, int modifiers) const {
    switch (key) {
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Alt:
    case Qt::Key_Meta:
    case Qt::Key_AltGr:
    case Qt::Key_unknown:
        return {};
    default:
        break;
    }
    // Keypad is a location, not a different shortcut.
    const auto mods = Qt::KeyboardModifiers::fromInt(static_cast<unsigned int>(modifiers)) &
                      ~Qt::KeypadModifier;
    return QKeySequence(QKeyCombination(mods, static_cast<Qt::Key>(key))).toString(QKeySequence::PortableText);
}

QStringList ActionRegistry::conflicts() const {
    QStringList pairs;
    // O(actions²) over ~50 actions, run by the smoke check, not per key press.
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (!entries_[i].action) continue;
        const QString keys = canonical(entries_[i].action->property("keys").toString());
        if (keys.isEmpty()) continue;
        for (std::size_t j = i + 1; j < entries_.size(); ++j) {
            if (entries_[j].action && canonical(entries_[j].action->property("keys").toString()) == keys) {
                pairs.append(entries_[i].id + QLatin1Char(' ') + entries_[j].id);
            }
        }
    }
    return pairs;
}

bool ActionRegistry::trigger(const QString& id) {
    Entry* entry = find(id);
    if (entry == nullptr || !entry->action->property("enabled").toBool()) return false;
    return QMetaObject::invokeMethod(entry->action, "trigger");
}
