// Effect library organisation: the bundled plugin folders, the plugins Z
// writes at startup, duplicate-id handling and the effects browser tree.
//
// Guards against the problems the reorganisation fixed: the same effect
// listed several times under different names and folders, shader files that
// shadowed built-in (decoder) effects so the shader never ran, and
// generated defaults landing in different folders from the shipped ones.

#include "engine/builtineffects.h"
#include "engine/builtintransitions.h"
#include "engine/pluginmanager.h"
#include "ui/components/effectsbrowser.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>
#include <QTreeWidget>

#include <cassert>
#include <cstdio>
#include <iostream>
#include <map>

namespace {

QStringList fragFiles(const QString& root) {
    QStringList files;
    QDirIterator it(root, {"*.frag"}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) files << QDir(root).relativeFilePath(it.next());
    files.sort();
    return files;
}

const ShaderPlugin* plugin(const std::string& id) {
    return PluginManager::instance().findPlugin(id);
}

void checkBundledLayout(const QString& pluginsDir) {
    const QStringList files = fragFiles(pluginsDir);
    assert(!files.isEmpty());
    std::map<QString, QStringList> byId;
    for (const QString& file : files) byId[QFileInfo(file).completeBaseName()] << file;
    for (const auto& [id, paths] : byId) {
        if (paths.size() > 1) std::printf("duplicate plugin id %s: %s\n", qPrintable(id), qPrintable(paths.join(", ")));
        assert(paths.size() == 1);
        // A shader named like a built-in effect would never run.
        assert(!BuiltinEffects::isDecoderEffect(id.toStdString()));
    }

    PluginManager::instance().scanPluginsDir(pluginsDir.toStdString());
    for (const char* id : {"gpu_and", "gpu_or", "gpu_xor", "gpu_xnor", "gpu_nand", "xor_gate", "feedback_xor", "bit_rotate"}) {
        assert(plugin(id) && plugin(id)->category == "Bitwise Logic");
    }
    assert(plugin("gpu_xor")->name == "XOR (Modern GPU)");
    for (const char* id : {"block_smear", "macroblock"}) {
        assert(plugin(id) && plugin(id)->category == "Datamosh");
    }
    assert(plugin("crt") && plugin("crt")->category == "CRT & VHS");
    for (const auto& p : PluginManager::instance().getPlugins()) {
        for (const char* retired : {"Glitch & Datamosh", "Legacy", "Legacy CPU", "Shit", "Concept", "Stylize & FX"}) {
            assert(QString::fromStdString(p.category).section('/', 0, 0) != QString(retired));
        }
    }
    std::cout << "[PASS] Bundled plugins: unique ids, no built-in ids, expected categories\n";
}

void checkGeneratedDefaultsMatchBundle(const QString& pluginsDir) {
    QTemporaryDir temp;
    assert(temp.isValid());
    PluginManager::instance().createDefaultPlugins(temp.path().toStdString());
    const QStringList generated = fragFiles(temp.path());
    assert(!generated.isEmpty());
    for (const QString& file : generated) {
        // Same folder as the shipped copy, so a fresh install never holds the
        // same effect twice.
        if (!QFileInfo::exists(pluginsDir + "/" + file)) std::printf("generated %s is not in the bundle\n", qPrintable(file));
        assert(QFileInfo::exists(pluginsDir + "/" + file));
        assert(!BuiltinEffects::isDecoderEffect(QFileInfo(file).completeBaseName().toStdString()));
    }
    std::cout << "[PASS] " << generated.size() << " generated default plugins match the bundled folders\n";
}

void writeFrag(const QString& path, const QString& name, const QDateTime& modified) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    assert(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QString("#version 330 core\n// @name %1\nvoid main() {}\n").arg(name).toUtf8());
    file.close();
    assert(file.open(QIODevice::ReadWrite));
    assert(file.setFileTime(modified, QFileDevice::FileModificationTime));
    file.close();
}

void checkDuplicateIdsPreferNewest() {
    QTemporaryDir temp;
    assert(temp.isValid());
    const QDateTime now = QDateTime::currentDateTime();
    writeFrag(temp.path() + "/Old Folder/dup.frag", "Old copy", now.addDays(-30));
    writeFrag(temp.path() + "/New Folder/dup.frag", "New copy", now.addSecs(-60));
    // A leftover copy of the retired shader "datamosh" transition is ignored.
    writeFrag(temp.path() + "/Transitions/datamosh_transition.frag", "Datamosh Transition", now);
    PluginManager::instance().scanPluginsDir(temp.path().toStdString());
    // One shader plugin plus the built-in codec transitions.
    assert(PluginManager::instance().getPlugins().size() == 1 + BuiltinTransitions::all().size());
    assert(!plugin("datamosh_transition"));
    assert(plugin("datamosh_melt") && plugin("datamosh_melt")->codecTransition);
    assert(plugin("dup")->name == "New copy" && plugin("dup")->category == "New Folder");

    // The rule is the modification time, not the folder name.
    writeFrag(temp.path() + "/Old Folder/dup.frag", "Edited copy", now);
    PluginManager::instance().scanPluginsDir(temp.path().toStdString());
    assert(plugin("dup")->name == "Edited copy" && plugin("dup")->category == "Old Folder");
    std::cout << "[PASS] Duplicate plugin ids: the most recently modified file wins\n";
}

QTreeWidgetItem* childNamed(QTreeWidgetItem* parent, const QString& text) {
    for (int i = 0; i < parent->childCount(); ++i) {
        if (parent->child(i)->text(0) == text) return parent->child(i);
    }
    return nullptr;
}

void collectIds(QTreeWidgetItem* item, std::map<QString, QStringList>& out, const QString& path) {
    for (int i = 0; i < item->childCount(); ++i) {
        QTreeWidgetItem* child = item->child(i);
        const QString childPath = path + "/" + child->text(0);
        const QString id = child->data(0, Qt::UserRole).toString();
        if (!id.isEmpty()) out[id] << childPath;
        collectIds(child, out, childPath);
    }
}

void checkBrowserTree(const QString& pluginsDir) {
    PluginManager::instance().scanPluginsDir(pluginsDir.toStdString());
    EffectsBrowser browser;
    QTreeWidget* tree = browser.getTreeWidget();
    assert(tree->topLevelItemCount() == 3);
    QTreeWidgetItem* effects = tree->topLevelItem(0);
    QTreeWidgetItem* transitions = tree->topLevelItem(1);
    QTreeWidgetItem* audioTransitions = tree->topLevelItem(2);
    assert(effects->text(0) == "Effects" && transitions->text(0) == "Transitions" &&
           audioTransitions->text(0) == "Audio Transitions");

    std::map<QString, QStringList> ids;
    collectIds(effects, ids, "Effects");
    collectIds(transitions, ids, "Transitions");
    collectIds(audioTransitions, ids, "Audio Transitions");
    for (const auto& [id, paths] : ids) {
        if (paths.size() > 1) std::printf("listed more than once: %s\n", qPrintable(paths.join(", ")));
        assert(paths.size() == 1);
    }
    auto where = [&](const char* id) { return ids.count(id) ? ids[id].front() : QString(); };
    assert(where("datamosh") == "Effects/Datamosh/Datamoshing");
    assert(where("datamosh_bloom") == "Effects/Datamosh/Datamosh Bloom");
    assert(where("cpu_xor") == "Effects/Bitwise Logic/XOR (Legacy CPU)");
    assert(where("gpu_xor") == "Effects/Bitwise Logic/XOR (Modern GPU)");
    assert(where("optical_smear") == "Effects/Motion & Audio/Optical Smear");
    assert(where("cross_dissolve") == "Transitions/Basic/Cross Dissolve");
    assert(where("datamosh_melt") == "Transitions/Datamosh/Datamosh Melt");
    assert(where("datamosh_bloom_transition") == "Transitions/Datamosh/Datamosh Bloom");
    assert(ids.count("datamosh_transition") == 0); // retired shader imitation
    assert(where("audio_constant_power") == "Audio Transitions/Crossfade/Constant Power");
    assert(where("audio_constant_gain") == "Audio Transitions/Crossfade/Constant Gain");
    assert(where("audio_exponential_fade") == "Audio Transitions/Crossfade/Exponential Fade");
    // Every bundled transition shader declares a uniform for each parameter.
    for (const auto& plugin : PluginManager::instance().getPlugins()) {
        if (!QString::fromStdString(plugin.category).startsWith("Transitions") || plugin.codecTransition) continue;
        QFile file(QString::fromStdString(plugin.fragmentShaderPath));
        assert(file.open(QIODevice::ReadOnly));
        const QString source = QString::fromUtf8(file.readAll());
        for (const auto& param : plugin.parameters) {
            if (!source.contains(QString("uniform float %1;").arg(QString::fromStdString(param.name)))) {
                std::printf("%s: parameter %s has no uniform\n", plugin.id.c_str(), param.name.c_str());
                assert(false);
            }
        }
        assert(plugin.description != "No description");
    }
    assert(ids.count("object_mask") == 0);

    // Legacy and modern variants sit next to each other.
    QTreeWidgetItem* logic = childNamed(effects, "Bitwise Logic");
    assert(logic);
    QStringList order;
    for (int i = 0; i < logic->childCount(); ++i) order << logic->child(i)->text(0);
    assert(order.indexOf("XOR (Modern GPU)") == order.indexOf("XOR (Legacy CPU)") + 1);

    const QString snapshotDir = qEnvironmentVariable("Z_TEST_SNAPSHOT_DIR");
    if (!snapshotDir.isEmpty()) {
        for (const char* category : {"Bitwise Logic", "Datamosh"}) {
            if (QTreeWidgetItem* folder = childNamed(effects, category)) folder->setExpanded(true);
        }
        browser.resize(340, 900);
        browser.show();
        QApplication::processEvents();
        browser.grab().save(snapshotDir + "/effects_browser.png");
        QFile listing(snapshotDir + "/effects_browser.txt");
        if (listing.open(QIODevice::WriteOnly | QIODevice::Text)) {
            for (const auto& [id, paths] : ids) listing.write((paths.front() + "  [" + id + "]\n").toUtf8());
        }
    }
    std::cout << "[PASS] Effects browser: every effect listed once, variants grouped by category\n";
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    const QString pluginsDir = QStringLiteral(Z_SOURCE_PLUGINS_DIR);
    checkBundledLayout(pluginsDir);
    checkGeneratedDefaultsMatchBundle(pluginsDir);
    checkDuplicateIdsPreferNewest();
    checkBrowserTree(pluginsDir);
    std::cout << "[PASS] Plugin tests\n";
    return 0;
}
