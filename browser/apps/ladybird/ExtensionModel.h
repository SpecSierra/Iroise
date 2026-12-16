/*
 * Iroise: the installed WebExtensions, as the engine reports them.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QAbstractListModel>
#include <QJsonArray>
#include <QVariantMap>

#include "../../../ui/protocol/EmbedProtocol.h"

// The engine keeps the extensions, checks what is installed and runs them; this lists them for the Silica pages and
// passes on what the user decides.
class ExtensionModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        ExtensionIdRole = Qt::UserRole + 1,
        NameRole,
        VersionRole,
        EnabledRole,
        PermissionsRole,
    };

    static ExtensionModel* instance();

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void install(const QString& path);
    Q_INVOKABLE void setExtensionEnabled(const QString& extensionId, bool enabled);
    Q_INVOKABLE void remove(const QString& extensionId);
    Q_INVOKABLE void answer(int promptId, int kind, bool accept);

    // What the engine said (LB_EMBED_EXTENSIONS, LB_EMBED_EXTENSION_PROMPT, LB_EMBED_EXTENSION_NOTICE).
    void report(const lb_embed_header& header, const QByteArray& json);

signals:
    // An extension asks to be installed, or for more permissions, and waits for answer().
    void prompted(int promptId, int kind, const QVariantMap& question);
    void notice(const QString& title, const QString& text);

private:
    explicit ExtensionModel(QObject* parent = nullptr);

    QJsonArray m_extensions;
};
