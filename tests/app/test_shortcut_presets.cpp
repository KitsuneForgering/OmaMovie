// Shortcut presets (ADR-0024): declared key, then the preset's, then the person's override. The
// table here is a made-up one for the rules; it is not any other editor's.
#include "action_registry.hpp"

#include <QQmlComponent>
#include <QQmlEngine>
#include <QTemporaryDir>
#include <QVariantMap>

#include <memory>

#include "oma_test.hpp"

// Not run under TSan: QQmlEngine's loader thread and the uninstrumented Qt it synchronises in are
// reported as a race (QObject::moveToThread, both sides inside libQt6Core). ActionRegistry itself
// is UI-thread only, so there is nothing of ours for TSan to check here.
#if defined(__SANITIZE_THREAD__)
constexpr bool kUnderTsan = true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
constexpr bool kUnderTsan = true;
#else
constexpr bool kUnderTsan = false;
#endif
#else
constexpr bool kUnderTsan = false;
#endif

namespace {

// Four actions as Main.qml declares them: two of them share Escape.
constexpr auto kActions = R"(
import QtQml
QtObject {
    component Act: QtObject { property string text; property string keys; signal triggered(QtObject source) }
    property Act split: Act { text: "Split"; keys: "Ctrl+B" }
    property Act palette: Act { text: "Palette"; keys: "Ctrl+K" }
    property Act remove: Act { text: "Remove"; keys: "Delete" }
    property Act lift: Act { text: "Lift"; keys: "Shift+Delete" }
    property Act done: Act { text: "Done"; keys: "Escape" }
    property Act leave: Act { text: "Leave"; keys: "Escape" }
}
)";

struct Fixture {
    QTemporaryDir dir;
    QQmlEngine engine;
    std::unique_ptr<QObject> actions;
    std::unique_ptr<ActionRegistry> registry;

    Fixture() { restart(); }

    // A new run of the app on the same settings file.
    void restart() {
        QQmlComponent component(&engine);
        component.setData(kActions, QUrl());
        actions.reset(component.create());
        registry = std::make_unique<ActionRegistry>(dir.filePath("shortcuts.ini"));
        registry->addPreset("swap", {{"split", "Ctrl+K"},
                                     {"palette", "Ctrl+Shift+P"},
                                     {"remove", "Shift+Delete"},
                                     {"lift", "Delete"}});
        registry->addPreset("takes", {{"split", "Ctrl+K"}});
        registry->addPreset("twice", {{"split", "F1"}, {"lift", "F1"}});
        registry->addPreset("typo", {{"splti", "F1"}});
        registry->attach(actions.get());
    }

    QString keys(const char* id) const {
        return actions->property(id).value<QObject*>()->property("keys").toString();
    }
};

bool preset_applies_and_persists() {
    Fixture f;
    if (!f.registry->setPreset("swap").isEmpty())
        return false;
    const auto swapped = [&] {
        return f.registry->preset() == "swap" && f.keys("split") == "Ctrl+K" &&
               f.keys("palette") == "Ctrl+Shift+P" && f.keys("remove") == "Shift+Del" &&
               f.keys("lift") == "Del" && f.keys("done") == "Escape" && f.keys("leave") == "Escape";
    };
    if (!swapped())
        return false;
    f.restart();
    if (!swapped())
        return false;
    return f.registry->setPreset("").isEmpty() && f.keys("split") == "Ctrl+B" &&
           f.keys("palette") == "Ctrl+K" && f.keys("remove") == "Delete";
}

bool preset_takes_a_declared_key() {
    Fixture f;
    return f.registry->setPreset("takes").isEmpty() && f.keys("split") == "Ctrl+K" &&
           f.keys("palette").isEmpty();
}

bool override_wins_and_reset_returns_to_the_preset() {
    Fixture f;
    if (!f.registry->remap("done", "Ctrl+K").contains("Palette")) // taken: still refused
        return false;
    if (!f.registry->remap("lift", "Ctrl+Shift+P").isEmpty() ||
        !f.registry->setPreset("swap").isEmpty())
        return false;
    // The override holds the key the preset gives the palette.
    if (f.keys("lift") != "Ctrl+Shift+P" || !f.keys("palette").isEmpty())
        return false;
    for (const QVariant& row : f.registry->search("palette")) {
        const QVariantMap map = row.toMap();
        if (map["id"] == "palette" && map["takenBy"] != "Lift")
            return false;
    }
    f.registry->reset("lift");
    return f.keys("lift") == "Del" && f.keys("palette") == "Ctrl+Shift+P" &&
           f.registry->conflicts() == QStringList{"done leave"};
}

bool bad_presets_change_nothing() {
    Fixture f;
    return f.registry->setPreset("swap").isEmpty() && !f.registry->setPreset("twice").isEmpty() &&
           !f.registry->setPreset("typo").isEmpty() && !f.registry->setPreset("none").isEmpty() &&
           f.registry->preset() == "swap" && f.keys("split") == "Ctrl+K";
}

} // namespace

void run_shortcut_preset_tests() {
    if (kUnderTsan)
        return;
    describe("Shortcut presets", {
        it("apply over the declared keys, persist and switch back",
           { expect(preset_applies_and_persists()).toBeTruthy(); });
        it("leave an unnamed action without the key they take",
           { expect(preset_takes_a_declared_key()).toBeTruthy(); });
        it("give way to the person's override until it is reset",
           { expect(override_wins_and_reset_returns_to_the_preset()).toBeTruthy(); });
        it("are refused whole when unknown or inconsistent",
           { expect(bad_presets_change_nothing()).toBeTruthy(); });
    });
}
