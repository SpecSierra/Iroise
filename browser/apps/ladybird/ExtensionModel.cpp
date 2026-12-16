/*
 * Iroise: the installed WebExtensions, as the engine reports them.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "ExtensionModel.h"

#include "LadybirdEngine.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>

ExtensionModel* ExtensionModel::instance()
{
    static ExtensionModel* model = new ExtensionModel(QCoreApplication::instance());
    return model;
}

ExtensionModel::ExtensionModel(QObject* parent)
    : QAbstractListModel(parent)
{
}

int ExtensionModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : m_extensions.size();
}

QVariant ExtensionModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= m_extensions.size())
        return QVariant();
    const QJsonObject extension = m_extensions.at(index.row()).toObject();
    switch (role) {
    case ExtensionIdRole:
        return extension.value(QStringLiteral("id")).toString();
    case NameRole:
        return extension.value(QStringLiteral("name")).toString();
    case VersionRole:
        return extension.value(QStringLiteral("version")).toString();
    case EnabledRole:
        return extension.value(QStringLiteral("enabled")).toBool();
    case PermissionsRole: {
        QStringList lines;
        for (const QJsonValue& line : extension.value(QStringLiteral("permissions")).toArray())
            lines.append(line.toString());
        return lines.join(QLatin1Char('\n'));
    }
    case HasActionRole:
        return extension.value(QStringLiteral("hasAction")).toBool();
    case HasOptionsRole:
        return extension.value(QStringLiteral("hasOptions")).toBool();
    }
    return QVariant();
}

QHash<int, QByteArray> ExtensionModel::roleNames() const
{
    return {
        { ExtensionIdRole, "extensionId" },
        { NameRole, "name" },
        { VersionRole, "version" },
        { EnabledRole, "extensionEnabled" },
        { PermissionsRole, "permissions" },
        { HasActionRole, "hasAction" },
        { HasOptionsRole, "hasOptions" },
    };
}

bool ExtensionModel::contains(const QString& extensionId) const
{
    for (const QJsonValue& extension : m_extensions) {
        if (extension.toObject().value(QStringLiteral("id")).toString() == extensionId)
            return true;
    }
    return false;
}

void ExtensionModel::refresh()
{
    LadybirdEngine::instance()->send(0, LB_EMBED_EXTENSIONS_LIST);
}

void ExtensionModel::install(const QString& path)
{
    LadybirdEngine::instance()->send(0, LB_EMBED_EXTENSION_INSTALL, 0, 0, 0, 0, 0, path.toUtf8());
}

void ExtensionModel::setExtensionEnabled(const QString& extensionId, bool enabled)
{
    LadybirdEngine::instance()->send(0, LB_EMBED_EXTENSION_SET_ENABLED, enabled ? 1 : 0, 0, 0, 0, 0, extensionId.toUtf8());
}

void ExtensionModel::remove(const QString& extensionId)
{
    LadybirdEngine::instance()->send(0, LB_EMBED_EXTENSION_REMOVE, 0, 0, 0, 0, 0, extensionId.toUtf8());
}

void ExtensionModel::answer(int promptId, int kind, bool accept)
{
    LadybirdEngine::instance()->send(0, LB_EMBED_EXTENSION_ANSWER, promptId, kind, accept ? 1 : 0);
}

void ExtensionModel::click(const QString& extensionId)
{
    LadybirdEngine::instance()->send(0, LB_EMBED_EXTENSION_CLICK, 0, 0, 0, 0, 0, extensionId.toUtf8());
}

void ExtensionModel::openOptions(const QString& extensionId)
{
    LadybirdEngine::instance()->send(0, LB_EMBED_EXTENSION_OPTIONS, 0, 0, 0, 0, 0, extensionId.toUtf8());
}

void ExtensionModel::report(const lb_embed_header& header, const QByteArray& json)
{
    const QJsonDocument document = QJsonDocument::fromJson(json);
    switch (header.type) {
    case LB_EMBED_EXTENSIONS:
        beginResetModel();
        m_extensions = document.array();
        endResetModel();
        break;
    case LB_EMBED_EXTENSION_PROMPT:
        emit prompted(header.a, header.b, document.object().toVariantMap());
        break;
    case LB_EMBED_EXTENSION_NOTICE:
        emit notice(document.object().value(QStringLiteral("title")).toString(),
            document.object().value(QStringLiteral("text")).toString());
        break;
    case LB_EMBED_EXTENSION_POPUP:
        if (header.a)
            emit popupOpened(static_cast<int>(header.view), header.b);
        else
            emit popupClosed(static_cast<int>(header.view));
        break;
    case LB_EMBED_ACTIVATE_VIEW:
        emit activateRequested(static_cast<int>(header.view));
        break;
    default:
        break;
    }
}
