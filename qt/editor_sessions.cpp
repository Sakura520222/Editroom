#include "editor_sessions.hpp"

#include "mcp.hpp"
#include "speech_library.hpp"
#include "preview.hpp"
#include "scrub_cache.hpp"
#include "workspace.hpp"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>

namespace {
const auto filesKey = QStringLiteral("session/files");
const auto activeKey = QStringLiteral("session/active");
const auto slotsKey = QStringLiteral("session/slots");
const auto activeSlotKey = QStringLiteral("session/activeSlot");
const auto audioScrubbingKey = QStringLiteral("view/audioScrubbing");
const auto skimmingKey = QStringLiteral("view/skimming");
const auto slotKey = QStringLiteral("id");
const auto pathKey = QStringLiteral("path");

struct SavedTab {
    QUuid slot;
    QString path;
};

QUuid recoverySlot(const QString &path)
{
    return QUuid::fromString(QFileInfo(path).completeBaseName().section(u'-', 1));
}

QString identity(const QString &path)
{
    if (path.isEmpty())
        return {};
    const QFileInfo file(path);
    const QString resolved = file.canonicalFilePath();
    QString key = QDir::cleanPath(resolved.isEmpty() ? file.absoluteFilePath() : resolved);
#ifdef Q_OS_WIN
    return key.toCaseFolded();
#else
    return key;
#endif
}
} // namespace

EditorSessions::EditorSessions(const QString &directory, bool remember, QObject *parent)
    : QObject(parent),
      m_directory(directory.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
                                     : QDir(directory).absolutePath()),
      m_remember(remember && !m_directory.isEmpty()),
      m_services{std::make_shared<QtExportQueue>(), std::make_shared<QtMcp>(nullptr),
                 std::make_shared<EditorClipboard>(), std::make_shared<PreviewThread>(),
                 m_remember ? std::make_shared<QtScrubCache>(directory.isEmpty()
                     ? QString{} : QDir(m_directory).filePath(QStringLiteral("ScrubCache"))) : nullptr},
      m_previews(std::make_shared<PreviewRegistry>())
{
    const QString cache = !directory.isEmpty() ? m_directory :
        m_remember ? QStandardPaths::writableLocation(QStandardPaths::CacheLocation) : QString{};
    if (!cache.isEmpty())
        m_services.mcp->speechLibrary().setDirectory(QDir(cache).filePath(QStringLiteral("transcripts")));
    if (m_remember) {
        QDir().mkpath(m_directory);
        const QSettings settings(settingsFile(), QSettings::IniFormat);
        m_audioScrubbing = settings.value(audioScrubbingKey, false).toBool();
        m_skimming = settings.value(skimmingKey, true).toBool();
    }
}

EditorSessions::~EditorSessions()
{
    m_services.mcp->stop();
    m_services.mcp->setEditor(nullptr);
    m_services.exports->shutdown();
}

QString EditorSessions::settingsFile() const
{
    return QDir(m_directory).filePath(QStringLiteral("session.ini"));
}

EditorSessions::Editor EditorSessions::makeEditor(const QUuid &slot)
{
    auto editor = std::make_unique<EditorController>(std::make_shared<PreviewStore>(), this, m_services);
    editor->setForeground(false);
    editor->setScrubPreferences(m_audioScrubbing, m_skimming);
    editor->attachSourcePreview(m_previews);
    if (m_remember) {
        editor->enableWorkspace(m_directory, false);
        if (!slot.isNull())
            editor->m_workspace->m_slot = slot;
    }
    return editor;
}

void EditorSessions::addEditor(Editor editor, int index)
{
    m_previews->insert(editor->m_previewId, editor->m_preview);
    connect(editor.get(), &EditorController::documentChanged, this, [this] {
        Q_EMIT tabsChanged();
        persist();
    });
    connect(editor.get(), &EditorController::importingChanged, this, &EditorSessions::tabsChanged);
    connect(editor.get(), &EditorController::scrubPreferencesChanged, this, [this, origin = editor.get()] {
        if (m_audioScrubbing == origin->audioScrubbing() && m_skimming == origin->skimming())
            return;
        m_audioScrubbing = origin->audioScrubbing();
        m_skimming = origin->skimming();
        for (const auto &other : m_editors)
            other->setScrubPreferences(m_audioScrubbing, m_skimming);
        if (m_remember) {
            QSettings settings(settingsFile(), QSettings::IniFormat);
            settings.setValue(audioScrubbingKey, m_audioScrubbing);
            settings.setValue(skimmingKey, m_skimming);
        }
    });
    m_editors.insert(m_editors.begin() + index, std::move(editor));
}

void EditorSessions::restore()
{
    if (!m_editors.empty())
        return;
    m_restoring = true;
    const int index = m_remember ? restoreSaved() : -1;
    if (m_editors.empty())
        addEditor(makeEditor(), 0);
    activate(nullptr, index < 0 ? 0 : index);
    m_restoring = false;
    persist();
}

int EditorSessions::restoreSaved()
{
    const QSettings settings(settingsFile(), QSettings::IniFormat);
    m_lastSlots = settings.value(slotsKey).toList();
    m_lastActiveSlot = QUuid::fromString(settings.value(activeSlotKey).toString());
    std::vector<SavedTab> tabs;
    QSet<QUuid> seenSlots;
    for (const QVariant &value : m_lastSlots) {
        const QVariantMap record = value.toMap();
        const QUuid slot = QUuid::fromString(record.value(slotKey).toString());
        if (slot.isNull() || seenSlots.contains(slot))
            continue;
        const QString path = record.value(pathKey).toString();
        tabs.push_back({slot, QDir::isAbsolutePath(path) ? path : QString{}});
        seenSlots.insert(slot);
    }

    Editor first = makeEditor();
    QString warning;
    const QStringList sources = first->m_workspace->recoveryCopies(warning);
    QHash<QUuid, QStringList> bySlot;
    for (const QString &source : sources)
        bySlot[recoverySlot(source)].append(source);

    const auto applyDocument = [](Editor &editor, WorkspaceDocument document) {
        editor->replaceProject(std::move(document.project), document.path);
        if (document.dirty)
            editor->m_savedRevision = 0;
        editor->setStatus(document.message);
    };
    QSet<QString> claimed;
    const auto recover = [&](Editor &editor, const QString &source, const std::optional<QString> &expectedOrigin) {
        WorkspaceDocument document = editor->m_workspace->restoreCopy(source, namedDocuments(), expectedOrigin);
        if (!document.project) {
            if (warning.isEmpty())
                warning = document.message;
            return false;
        }
        applyDocument(editor, std::move(document));
        claimed.insert(source);
        return true;
    };
    const auto open = [&](Editor &editor, const QString &path) {
        if (findFile(path) >= 0 || !QDir::isAbsolutePath(path))
            return false;
        if (editor->openProject(QUrl::fromLocalFile(path)))
            return true;
        if (warning.isEmpty())
            warning = editor->status();
        return false;
    };

    int activeIndex = -1;
    QStringList separatedOriginals;
    for (const SavedTab &tab : tabs) {
        Editor editor = makeEditor(tab.slot);
        const auto matches = bySlot.constFind(tab.slot);
        const bool recovered = matches != bySlot.cend() && std::any_of(matches->cbegin(), matches->cend(),
            [&](const QString &source) { return recover(editor, source, tab.path); });
        if (!recovered && !tab.path.isEmpty() && !open(editor, tab.path))
            continue;
        if (recovered && !tab.path.isEmpty() && editor->projectUrl().isEmpty())
            separatedOriginals.append(tab.path);
        if (tab.slot == m_lastActiveSlot)
            activeIndex = int(m_editors.size());
        addEditor(std::move(editor), int(m_editors.size()));
    }

    // Keep snapshots from older versions or other crashed processes, including copies of an occupied slot.
    for (const QString &source : sources) {
        if (claimed.contains(source))
            continue;
        Editor editor = makeEditor();
        if (recover(editor, source, std::nullopt))
            addEditor(std::move(editor), int(m_editors.size()));
    }

    if (tabs.empty()) {
        const QStringList paths = settings.value(filesKey).toStringList();
        if (paths.isEmpty() && m_editors.empty()) {
            WorkspaceDocument document = first->m_workspace->restoreLast(warning);
            if (document.project)
                applyDocument(first, std::move(document));
            addEditor(std::move(first), 0);
        }
        for (const QString &path : paths) {
            Editor editor = makeEditor();
            if (open(editor, path))
                addEditor(std::move(editor), int(m_editors.size()));
        }
        QStringList order;
        for (const QString &path : paths)
            order.append(identity(path));
        const auto position = [&](const Editor &editor) {
            const qsizetype index = order.indexOf(identity(editor->projectUrl().toLocalFile()));
            return index < 0 ? order.size() : index;
        };
        std::stable_sort(m_editors.begin(), m_editors.end(),
            [&](const Editor &a, const Editor &b) { return position(a) < position(b); });
        activeIndex = findFile(settings.value(activeKey).toString());
    } else {
        for (const QString &path : separatedOriginals) {
            Editor editor = makeEditor();
            if (open(editor, path))
                addEditor(std::move(editor), int(m_editors.size()));
        }
    }
    if (m_editors.empty())
        addEditor(std::move(first), 0);
    EditorController *front = m_editors[activeIndex < 0 ? 0 : activeIndex].get();
    if (!warning.isEmpty() && !front->dirty())
        front->setStatus(warning);
    return activeIndex;
}

EditorController *EditorSessions::active() const
{
    return m_active;
}

int EditorSessions::currentIndex() const { return m_current; }

QVariantList EditorSessions::tabs() const
{
    QVariantList tabs;
    tabs.reserve(qsizetype(m_editors.size()));
    for (const Editor &editor : m_editors) {
        tabs.append(QVariantMap{{QStringLiteral("title"), editor->title()},
            {QStringLiteral("path"), editor->projectUrl().toLocalFile()},
            {QStringLiteral("viewIdentity"), editor->viewIdentity()},
            {QStringLiteral("dirty"), editor->dirty()}, {QStringLiteral("importing"), editor->importing()}});
    }
    return tabs;
}

bool EditorSessions::hasDirty() const
{
    return std::any_of(m_editors.begin(), m_editors.end(), [](const auto &entry) { return entry->dirty(); });
}

bool EditorSessions::hasImports() const
{
    return std::any_of(m_editors.begin(), m_editors.end(), [](const auto &entry) { return entry->importing(); });
}

std::shared_ptr<PreviewRegistry> EditorSessions::previews() const { return m_previews; }

QStringList EditorSessions::namedDocuments() const
{
    QStringList paths;
    for (const Editor &editor : m_editors) {
        const QString path = editor->projectUrl().toLocalFile();
        if (!path.isEmpty())
            paths.append(path);
    }
    return paths;
}

int EditorSessions::findFile(const QString &path) const
{
    const QString key = identity(path);
    if (key.isEmpty())
        return -1;
    for (int i = 0; i < int(m_editors.size()); i++)
        if (identity(m_editors[i]->projectUrl().toLocalFile()) == key)
            return i;
    return -1;
}

void EditorSessions::activate(EditorController *previous, int index)
{
    EditorController *next = m_editors[index].get();
    const bool didSwitch = previous != next;
    const bool didReindex = m_current != index;
    if (didSwitch) {
        Q_EMIT activeAboutToChange();
        if (previous)
            previous->setForeground(false);
        next->setForeground(true);
        m_services.mcp->setEditor(next);
    }
    m_current = index;
    m_active = next;
    if (didSwitch)
        Q_EMIT activeChanged();
    if (didReindex)
        Q_EMIT currentIndexChanged();
    Q_EMIT tabsChanged();
    persist();
}

void EditorSessions::selectTab(int index)
{
    if (index >= 0 && index < int(m_editors.size()) && index != m_current)
        activate(active(), index);
}

void EditorSessions::newTab()
{
    EditorController *previous = active();
    const int index = m_current + 1;
    addEditor(makeEditor(), index);
    activate(previous, index);
}

bool EditorSessions::openFile(const QUrl &file)
{
    if (!file.isLocalFile())
        return false;
    int index = findFile(file.toLocalFile());
    if (index >= 0) {
        selectTab(index);
        return true;
    }
    EditorController *previous = active();
    if (previous && previous->projectUrl().isEmpty() && !previous->dirty() && !previous->importing())
        return previous->openProject(file);
    Editor editor = makeEditor();
    if (!editor->openProject(file)) {
        if (previous)
            previous->setStatus(editor->status());
        return false;
    }
    index = m_current + 1;
    addEditor(std::move(editor), index);
    activate(previous, index);
    return true;
}

bool EditorSessions::saveActive(const QUrl &file)
{
    if (!active())
        return false;
    const int open = findFile(file.toLocalFile());
    if (open >= 0 && open != m_current) {
        active()->setStatus(tr("This project is already open in another tab."));
        return false;
    }
    return active()->saveProject(file);
}

bool EditorSessions::closeTab(int index, bool discardDirty)
{
    if (index < 0 || index >= int(m_editors.size()))
        return false;
    EditorController *item = m_editors[index].get();
    if (item->importing() || (item->dirty() && !discardDirty))
        return false;
    if (m_editors.size() == 1) {
        item->newProject();
        return true;
    }
    item->discardRecovery();
    EditorController *previous = active();
    Editor removed = std::move(m_editors[index]);
    m_editors.erase(m_editors.begin() + index);
    const int next = index == m_current ? std::min(index, int(m_editors.size()) - 1)
                                       : m_current - (index < m_current ? 1 : 0);
    m_previews->remove(removed->m_previewId);
    activate(previous, next);
    return true;
}

bool EditorSessions::prepareQuit()
{
    if (hasImports())
        return false;
    for (int i = 0; i < int(m_editors.size()); i++) {
        EditorController *editor = m_editors[i].get();
        if (!editor->dirty() || !editor->m_workspace)
            continue;
        QString error;
        if (!editor->m_workspace->flush(&error)) {
            selectTab(i);
            editor->setStatus(error.isEmpty() ? tr("Could not save a recovery copy.") : error);
            return false;
        }
    }
    persist();
    return true;
}

void EditorSessions::setAutosaveEnabled(bool enabled)
{
    for (const Editor &editor : m_editors)
        editor->setAutosaveEnabled(enabled);
}

void EditorSessions::persist()
{
    if (!m_remember || m_restoring)
        return;
    QVariantList records;
    records.reserve(qsizetype(m_editors.size()));
    for (const Editor &editor : m_editors) {
        records.append(QVariantMap{
            {slotKey, editor->m_workspace->m_slot.toString(QUuid::WithoutBraces)},
            {pathKey, editor->projectUrl().toLocalFile()}});
    }
    const QUuid activeSlot = active() ? active()->m_workspace->m_slot : QUuid{};
    if (records == m_lastSlots && activeSlot == m_lastActiveSlot)
        return;
    QSettings settings(settingsFile(), QSettings::IniFormat);
    settings.setValue(slotsKey, records);
    settings.setValue(activeSlotKey, activeSlot.toString(QUuid::WithoutBraces));
    // Older builds can still reopen the named documents in their saved order.
    settings.setValue(filesKey, namedDocuments());
    settings.setValue(activeKey, active() ? active()->projectUrl().toLocalFile() : QString{});
    settings.sync();
    if (settings.status() == QSettings::NoError) {
        m_lastSlots = std::move(records);
        m_lastActiveSlot = activeSlot;
    } else if (active()) {
        active()->setStatus(tr("Could not remember the current tabs."));
    }
}
