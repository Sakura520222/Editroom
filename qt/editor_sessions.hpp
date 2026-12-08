#ifndef EDITROOM_QT_EDITOR_SESSIONS_HPP
#define EDITROOM_QT_EDITOR_SESSIONS_HPP

#include "editor.hpp"

#include <QObject>
#include <QStringList>
#include <QVariantList>

class PreviewRegistry;

class EditorSessions final : public QObject {
    Q_OBJECT
    Q_PROPERTY(EditorController *active READ active NOTIFY activeChanged FINAL)
    Q_PROPERTY(int currentIndex READ currentIndex NOTIFY currentIndexChanged FINAL)
    Q_PROPERTY(QVariantList tabs READ tabs NOTIFY tabsChanged FINAL)
    Q_PROPERTY(bool hasDirty READ hasDirty NOTIFY tabsChanged FINAL)
    Q_PROPERTY(bool hasImports READ hasImports NOTIFY tabsChanged FINAL)

public:
    explicit EditorSessions(const QString &directory = {}, bool remember = true, QObject *parent = nullptr);
    ~EditorSessions() override;

    void restore();
    EditorController *active() const;
    int currentIndex() const;
    QVariantList tabs() const;
    bool hasDirty() const;
    bool hasImports() const;
    std::shared_ptr<PreviewRegistry> previews() const;

    Q_INVOKABLE void selectTab(int index);
    Q_INVOKABLE void newTab();
    Q_INVOKABLE bool openFile(const QUrl &file);
    Q_INVOKABLE bool saveActive(const QUrl &file);
    Q_INVOKABLE bool closeTab(int index, bool discardDirty = false);
    Q_INVOKABLE bool prepareQuit();
    Q_INVOKABLE void setAutosaveEnabled(bool enabled);

Q_SIGNALS:
    void activeAboutToChange();
    void activeChanged();
    void currentIndexChanged();
    void tabsChanged();

private:
    using Editor = std::unique_ptr<EditorController>;

    Editor makeEditor(const QUuid &slot = {});
    void addEditor(Editor editor, int index);
    int restoreSaved();
    void activate(EditorController *previous, int index);
    QStringList namedDocuments() const;
    QString settingsFile() const;
    int findFile(const QString &path) const;
    void persist();

    const QString m_directory;
    const bool m_remember;
    EditorServices m_services;
    std::shared_ptr<PreviewRegistry> m_previews;
    std::vector<Editor> m_editors;
    EditorController *m_active = nullptr;
    int m_current = -1;
    bool m_restoring = false;
    bool m_audioScrubbing = false;
    bool m_skimming = true;
    QVariantList m_lastSlots;
    QUuid m_lastActiveSlot;
};

#endif
