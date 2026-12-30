#include "engine/builtineffects.h"
#include "engine/builtintransitions.h"
#include "engine/pluginmanager.h"
#include "engine/sandboxplugins.h"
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

#include "test_checks.h"
#include <cstdio>
#include <iostream>
#include <map>

namespace {

QStringList fragFiles(const QString& root, const QStringList& patterns = {"*.frag"}) {
    QStringList files;
    QDirIterator it(root, patterns, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) files << QDir(root).relativeFilePath(it.next());
    files.sort();
    return files;
}

const ShaderPlugin* plugin(const std::string& id) {
    return PluginManager::instance().findPlugin(id);
}

void checkBundledLayout(const QString& pluginsDir) {
    const QStringList files = fragFiles(pluginsDir, {"*.frag", "*.wasm"});
    Z_REQUIRE(!files.isEmpty());
    std::map<QString, QStringList> byId;
    for (const QString& file : files) byId[QFileInfo(file).completeBaseName()] << file;
    for (const auto& [id, paths] : byId) {
        if (paths.size() > 1) std::printf("duplicate plugin id %s: %s\n", qPrintable(id), qPrintable(paths.join(", ")));
        Z_REQUIRE(paths.size() == 1);
        // a shader named like a built-in effect would never run
        Z_REQUIRE(!BuiltinEffects::isDecoderEffect(id.toStdString()));
    }

    PluginManager::instance().scanPluginsDir(pluginsDir.toStdString());
    for (const char* id : {"gpu_and", "gpu_or", "gpu_xor", "gpu_xnor", "gpu_nand", "xor_gate", "feedback_xor", "bit_rotate"}) {
        Z_REQUIRE(plugin(id) && plugin(id)->category == "Bitwise Logic");
    }
    Z_REQUIRE(plugin("gpu_xor")->name == "XOR (Modern GPU)");
    for (const char* id : {"block_smear", "macroblock"}) {
        Z_REQUIRE(plugin(id) && plugin(id)->category == "Datamosh");
    }
    Z_REQUIRE(plugin("crt") && plugin("crt")->category == "CRT & VHS");
    // the bundled c++ example, when this build can run it
    if (SandboxPlugins::available()) {
        const ShaderPlugin* sort = plugin("span_sort");
        Z_REQUIRE(sort && sort->sandboxed && sort->category == "Glitch" && sort->name == "Span Sort");
        Z_REQUIRE(sort->parameters.size() == 5 && sort->parameters[3].name == "vertical" && sort->parameters[3].isBool);
        Z_REQUIRE(sort->description.find("sandbox") != std::string::npos);
    } else {
        Z_REQUIRE(!plugin("span_sort"));
    }
    for (const auto& p : PluginManager::instance().getPlugins()) {
        Z_REQUIRE(p.sandboxed == QString::fromStdString(p.filePath).endsWith(".wasm"));
    }
    for (const auto& p : PluginManager::instance().getPlugins()) {
        for (const char* retired : {"Glitch & Datamosh", "Legacy", "Legacy CPU", "Shit", "Concept", "Stylize & FX"}) {
            Z_REQUIRE(QString::fromStdString(p.category).section('/', 0, 0) != QString(retired));
        }
    }
    std::cout << "[PASS] Bundled plugins: unique ids, no built-in ids, expected categories\n";
}

void checkGeneratedDefaultsMatchBundle(const QString& pluginsDir) {
    QTemporaryDir temp;
    Z_REQUIRE(temp.isValid());
    PluginManager::instance().createDefaultPlugins(temp.path().toStdString());
    const QStringList generated = fragFiles(temp.path());
    Z_REQUIRE(!generated.isEmpty());
    for (const QString& file : generated) {
        // same folder as the shipped copy, so a fresh install never holds the
        // same effect twice
        if (!QFileInfo::exists(pluginsDir + "/" + file)) std::printf("generated %s is not in the bundle\n", qPrintable(file));
        Z_REQUIRE(QFileInfo::exists(pluginsDir + "/" + file));
        Z_REQUIRE(!BuiltinEffects::isDecoderEffect(QFileInfo(file).completeBaseName().toStdString()));
    }
    std::cout << "[PASS] " << generated.size() << " generated default plugins match the bundled folders\n";
}

void writeFrag(const QString& path, const QString& name, const QDateTime& modified) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    Z_REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QString("#version 330 core\n// @name %1\nvoid main() {}\n").arg(name).toUtf8());
    file.close();
    Z_REQUIRE(file.open(QIODevice::ReadWrite));
    Z_REQUIRE(file.setFileTime(modified, QFileDevice::FileModificationTime));
    file.close();
}

void checkDuplicateIdsPreferNewest() {
    QTemporaryDir temp;
    Z_REQUIRE(temp.isValid());
    const QDateTime now = QDateTime::currentDateTime();
    writeFrag(temp.path() + "/Old Folder/dup.frag", "Old copy", now.addDays(-30));
    writeFrag(temp.path() + "/New Folder/dup.frag", "New copy", now.addSecs(-60));
    // a leftover copy of the retired shader "datamosh" transition is ignored
    writeFrag(temp.path() + "/Transitions/datamosh_transition.frag", "Datamosh Transition", now);
    PluginManager::instance().scanPluginsDir(temp.path().toStdString());
    // one shader plugin plus the built-in codec transitions
    Z_REQUIRE(PluginManager::instance().getPlugins().size() == 1 + BuiltinTransitions::all().size());
    Z_REQUIRE(!plugin("datamosh_transition"));
    Z_REQUIRE(plugin("datamosh_melt") && plugin("datamosh_melt")->codecTransition);
    Z_REQUIRE(plugin("dup")->name == "New copy" && plugin("dup")->category == "New Folder");

    // the rule is the modification time, not the folder name
    writeFrag(temp.path() + "/Old Folder/dup.frag", "Edited copy", now);
    Z_REQUIRE(PluginManager::instance().reload());
    Z_REQUIRE(plugin("dup")->name == "Edited copy" && plugin("dup")->category == "Old Folder");
    Z_REQUIRE(temp.remove());
    Z_REQUIRE(!PluginManager::instance().reload());
    Z_REQUIRE(plugin("dup") && plugin("dup")->name == "Edited copy");
    std::cout << "[PASS] Duplicate plugin ids: the most recently modified file wins\n";
}

// .wasm files: listed like shaders, never as transitions, broken ones skipped
void checkSandboxedLibrary(const QString& pluginsDir) {
    if (!SandboxPlugins::available()) {
        std::cout << "[SKIP] Built without the WebAssembly runtime\n";
        return;
    }
    QTemporaryDir temp;
    Z_REQUIRE(temp.isValid());
    const QString example = pluginsDir + "/Glitch/span_sort.wasm";
    const QDateTime now = QDateTime::currentDateTime();
    const auto copyTo = [&](const QString& relative, const QDateTime& modified) {
        const QString path = temp.path() + "/" + relative;
        QDir().mkpath(QFileInfo(path).absolutePath());
        Z_REQUIRE(QFile::copy(example, path));
        QFile file(path);
        Z_REQUIRE(file.open(QIODevice::ReadWrite));
        Z_REQUIRE(file.setFileTime(modified, QFileDevice::FileModificationTime));
    };
    copyTo("Mine/my_sort.wasm", now.addSecs(-60));
    copyTo("Transitions/sorted_wipe.wasm", now);
    // a shader with the same id, older: the module wins
    writeFrag(temp.path() + "/Other/my_sort.frag", "Shader copy", now.addDays(-1));
    {
        QDir().mkpath(temp.path() + "/Broken");
        QFile broken(temp.path() + "/Broken/broken.wasm");
        Z_REQUIRE(broken.open(QIODevice::WriteOnly));
        broken.write("\0asm but not really");
    }
    PluginManager::instance().scanPluginsDir(temp.path().toStdString());
    const ShaderPlugin* mine = plugin("my_sort");
    Z_REQUIRE(mine && mine->sandboxed && mine->category == "Mine" && mine->name == "Span Sort");
    Z_REQUIRE(!plugin("sorted_wipe") && !plugin("broken"));
    // reloading compiles the module again
    Z_REQUIRE(PluginManager::instance().reload());
    Z_REQUIRE(plugin("my_sort") && plugin("my_sort")->sandboxed);
    std::cout << "[PASS] Sandboxed plugins: listed by folder, kept out of transitions, broken modules skipped\n";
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
    Z_REQUIRE(tree->topLevelItemCount() == 4 && tree->topLevelItem(2)->text(0) == "3D Scenes");
    QTreeWidgetItem* effects = tree->topLevelItem(0);
    QTreeWidgetItem* transitions = tree->topLevelItem(1);
    QTreeWidgetItem* audioTransitions = tree->topLevelItem(3);
    Z_REQUIRE(effects->text(0) == "Effects" && transitions->text(0) == "Transitions" &&
           audioTransitions->text(0) == "Audio Transitions");

    std::map<QString, QStringList> ids;
    collectIds(effects, ids, "Effects");
    collectIds(transitions, ids, "Transitions");
    collectIds(audioTransitions, ids, "Audio Transitions");
    for (const auto& [id, paths] : ids) {
        if (paths.size() > 1) std::printf("listed more than once: %s\n", qPrintable(paths.join(", ")));
        Z_REQUIRE(paths.size() == 1);
    }
    auto where = [&](const char* id) { return ids.count(id) ? ids[id].front() : QString(); };
    Z_REQUIRE(where("datamosh") == "Effects/Datamosh/Datamoshing");
    Z_REQUIRE(where("datamosh_bloom") == "Effects/Datamosh/Datamosh Bloom");
    Z_REQUIRE(where("cpu_xor") == "Effects/Bitwise Logic/XOR (Legacy CPU)");
    Z_REQUIRE(where("gpu_xor") == "Effects/Bitwise Logic/XOR (Modern GPU)");
    Z_REQUIRE(where("optical_smear") == "Effects/Motion & Audio/Optical Smear");
    Z_REQUIRE(where("cross_dissolve") == "Transitions/Basic/Cross Dissolve");
    Z_REQUIRE(where("datamosh_melt") == "Transitions/Datamosh/Datamosh Melt");
    Z_REQUIRE(where("datamosh_bloom_transition") == "Transitions/Datamosh/Datamosh Bloom");
    Z_REQUIRE(ids.count("datamosh_transition") == 0); // retired shader imitation
    Z_REQUIRE(where("audio_constant_power") == "Audio Transitions/Crossfade/Constant Power");
    Z_REQUIRE(where("audio_constant_gain") == "Audio Transitions/Crossfade/Constant Gain");
    Z_REQUIRE(where("audio_exponential_fade") == "Audio Transitions/Crossfade/Exponential Fade");
    // every bundled transition shader declares a uniform for each parameter
    for (const auto& plugin : PluginManager::instance().getPlugins()) {
        if (!QString::fromStdString(plugin.category).startsWith("Transitions") || plugin.codecTransition) continue;
        QFile file(QString::fromStdString(plugin.filePath));
        Z_REQUIRE(file.open(QIODevice::ReadOnly));
        const QString source = QString::fromUtf8(file.readAll());
        for (const auto& param : plugin.parameters) {
            if (!source.contains(QString("uniform float %1;").arg(QString::fromStdString(param.name)))) {
                std::printf("%s: parameter %s has no uniform\n", plugin.id.c_str(), param.name.c_str());
                Z_REQUIRE(false);
            }
        }
        Z_REQUIRE(plugin.description != "No description");
    }
    Z_REQUIRE(ids.count("object_mask") == 0);
    if (SandboxPlugins::available()) Z_REQUIRE(where("span_sort") == "Effects/Glitch/Span Sort");

    // legacy and modern variants sit next to each other
    QTreeWidgetItem* logic = childNamed(effects, "Bitwise Logic");
    Z_REQUIRE(logic);
    QStringList order;
    for (int i = 0; i < logic->childCount(); ++i) order << logic->child(i)->text(0);
    Z_REQUIRE(order.indexOf("XOR (Modern GPU)") == order.indexOf("XOR (Legacy CPU)") + 1);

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
    checkSandboxedLibrary(pluginsDir);
    checkBrowserTree(pluginsDir);
    SandboxPlugins::shutdown();
    std::cout << "[PASS] Plugin tests\n";
    return 0;
}
