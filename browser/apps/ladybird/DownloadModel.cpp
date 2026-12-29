/*
 * Iroise: the downloads of this run, as the engine reports them.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "DownloadModel.h"

#include "LadybirdEngine.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QUrl>

DownloadModel* DownloadModel::instance()
{
    static DownloadModel* model = new DownloadModel(QCoreApplication::instance());
    return model;
}

DownloadModel::DownloadModel(QObject* parent)
    : QAbstractListModel(parent)
    , m_tick(new QTimer(this))
{
    m_clock.start();
    m_tick->setInterval(1000);
    connect(m_tick, &QTimer::timeout, this, &DownloadModel::sampleActive);
}

int DownloadModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : m_downloads.size();
}

QVariant DownloadModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= m_downloads.size())
        return QVariant();
    const Download& download = m_downloads.at(index.row());
    switch (role) {
    case DownloadIdRole:
        return download.id;
    case FileNameRole:
        return QFileInfo(download.path).fileName();
    case PathRole:
        return download.path;
    case UrlRole:
        return download.url;
    case ReceivedRole:
        return download.received;
    case TotalRole:
        return download.total;
    case ProgressRole:
        return download.total > 0 ? qreal(download.received) / qreal(download.total) : -1.0;
    case StatusRole:
        return download.status;
    case ErrorRole:
        return download.error;
    case SpeedRole:
        return download.speed;
    default:
        return QVariant();
    }
}

QHash<int, QByteArray> DownloadModel::roleNames() const
{
    return {
        { DownloadIdRole, "downloadId" },
        { FileNameRole, "fileName" },
        { PathRole, "path" },
        { UrlRole, "url" },
        { ReceivedRole, "received" },
        { TotalRole, "total" },
        { ProgressRole, "progress" },
        { StatusRole, "status" },
        { ErrorRole, "error" },
        { SpeedRole, "speed" },
    };
}

int DownloadModel::activeCount() const
{
    int count = 0;
    for (const Download& download : m_downloads)
        count += download.status == InProgress;
    return count;
}

int DownloadModel::askingId() const
{
    for (const Download& download : m_unlisted) {
        if (download.decision == Decision::Asking)
            return download.id;
    }
    return -1;
}

QString DownloadModel::askingFileName() const
{
    for (const Download& download : m_unlisted) {
        if (download.decision == Decision::Asking)
            return QFileInfo(download.path).fileName();
    }
    return QString();
}

QString DownloadModel::askingHost() const
{
    for (const Download& download : m_unlisted) {
        if (download.decision == Decision::Asking)
            return QUrl(download.url).host();
    }
    return QString();
}

qint64 DownloadModel::askingSize() const
{
    for (const Download& download : m_unlisted) {
        if (download.decision == Decision::Asking)
            return download.total;
    }
    return -1;
}

void DownloadModel::setFolders(const QString& incoming, const QString& downloads)
{
    m_incoming = QDir(incoming).absolutePath();
    m_downloadsFolder = QDir(downloads).absolutePath();
    // What an earlier run left there, never answered (the app ended first). NB: Not what is recent: the engine may
    // take a download of the last run up again.
    const QDateTime dayAgo = QDateTime::currentDateTime().addDays(-1);
    for (const QFileInfo& file : QDir(m_incoming).entryInfoList(QDir::Files | QDir::Hidden)) {
        if (file.lastModified() < dayAgo)
            QFile::remove(file.absoluteFilePath());
    }
}

void DownloadModel::start(const QString& url, bool isPrivate)
{
    m_startedByUser.append(qMakePair(url, m_clock.elapsed()));
    // A private tab's download goes out with the private session's cookies, not the user's own.
    LadybirdEngine::instance()->send(0, LB_EMBED_DOWNLOAD_START, isPrivate ? 1 : 0, 0, 0, 0, 0, url.toUtf8());
}

void DownloadModel::cancel(int downloadId)
{
    LadybirdEngine::instance()->send(0, LB_EMBED_DOWNLOAD_CANCEL, downloadId);
}

void DownloadModel::answer(bool save)
{
    int index = 0;
    while (index < m_unlisted.size() && m_unlisted.at(index).decision != Decision::Asking)
        ++index;
    if (index == m_unlisted.size())
        return;
    Download& download = m_unlisted[index];
    if (save) {
        download.decision = Decision::Save;
        Download saved = m_unlisted.takeAt(index);
        list(saved);
    } else {
        download.decision = Decision::Refused;
        if (download.status == InProgress) {
            // Its file goes once the engine says it stopped.
            cancel(download.id);
        } else {
            discard(download);
            m_unlisted.removeAt(index);
        }
    }
    emit askingChanged();
}

void DownloadModel::clearFinished()
{
    for (int row = m_downloads.size() - 1; row >= 0; --row) {
        if (m_downloads.at(row).status == InProgress)
            continue;
        beginRemoveRows(QModelIndex(), row, row);
        m_downloads.removeAt(row);
        endRemoveRows();
    }
}

DownloadModel::Download* DownloadModel::unlisted(int downloadId)
{
    for (Download& download : m_unlisted) {
        if (download.id == downloadId)
            return &download;
    }
    return nullptr;
}

int DownloadModel::rowOf(int downloadId) const
{
    for (int row = 0; row < m_downloads.size(); ++row) {
        if (m_downloads.at(row).id == downloadId)
            return row;
    }
    return -1;
}

// A download the user chose to save: on the list, and in the Downloads folder if it is already complete.
void DownloadModel::list(const Download& saved)
{
    beginInsertRows(QModelIndex(), 0, 0);
    m_downloads.prepend(saved);
    endInsertRows();
    Download& download = m_downloads.first();
    if (download.status == InProgress) {
        emit activeCountChanged();
        emit started(QFileInfo(download.path).fileName());
        updateTicking();
        return;
    }
    if (download.status == Completed)
        moveToDownloads(download);
    emit dataChanged(index(0), index(0));
    // NB: The status says whether the move worked.
    emit finished(QFileInfo(download.path).fileName(), download.path, download.status == Completed);
}

bool DownloadModel::takeStartedByUser(const QString& url)
{
    // NB: A request the engine never acted on must not speak for a page's download of the same address later.
    const qint64 oldest = m_clock.elapsed() - 120000;
    for (int i = m_startedByUser.size() - 1; i >= 0; --i) {
        if (m_startedByUser.at(i).second < oldest)
            m_startedByUser.removeAt(i);
    }
    for (int i = 0; i < m_startedByUser.size(); ++i) {
        if (m_startedByUser.at(i).first == url) {
            m_startedByUser.removeAt(i);
            return true;
        }
    }
    return false;
}

void DownloadModel::engineGone()
{
    m_startedByUser.clear();
    for (const Download& download : m_unlisted)
        discard(download);
    const bool wasAsking = askingId() != -1;
    m_unlisted.clear();
    if (wasAsking)
        emit askingChanged();
    for (int row = 0; row < m_downloads.size(); ++row) {
        Download& download = m_downloads[row];
        download.id = --m_goneId;
        const bool wasActive = download.status == InProgress;
        if (wasActive) {
            download.status = Failed;
            download.error = tr("The browser engine stopped");
            download.samples.clear();
            download.speed = -1;
        }
        emit dataChanged(index(row), index(row));
        if (wasActive) {
            emit activeCountChanged();
            emit finished(QFileInfo(download.path).fileName(), download.path, false);
        }
    }
    updateTicking();
}

bool DownloadModel::moveToDownloads(Download& download)
{
    if (m_incoming.isEmpty() || !download.path.startsWith(m_incoming + QLatin1Char('/')))
        return true;
    const QFileInfo file(download.path);
    // NB: Never over a file the user has: "name (2).ext" and on.
    const QString base = file.completeBaseName();
    const QString suffix = file.suffix().isEmpty() ? QString() : QLatin1Char('.') + file.suffix();
    QString target = m_downloadsFolder + QLatin1Char('/') + file.fileName();
    for (int number = 2; QFileInfo::exists(target); ++number)
        target = m_downloadsFolder + QLatin1Char('/') + base + QStringLiteral(" (%1)").arg(number) + suffix;
    if (!QFile::rename(download.path, target)) {
        if (!QFile::copy(download.path, target)) {
            qWarning("DownloadModel: cannot move %s into %s", qPrintable(download.path), qPrintable(m_downloadsFolder));
            // A copy cut short (a full disk) is no file of the user's.
            QFile::remove(target);
            download.status = Failed;
            download.error = tr("Could not save into the Downloads folder");
            return false;
        }
        QFile::remove(download.path);
    }
    download.path = target;
    return true;
}

// The speed over the last three seconds: from the newest sample before them (so that a download that just stalled
// slows down rather than stops at once) to now. Under half a second of samples tells nothing yet.
void DownloadModel::sample(Download& download)
{
    static constexpr qint64 window = 3000;
    const qint64 now = m_clock.elapsed();
    download.samples.append(qMakePair(now, download.received));
    while (download.samples.size() > 2 && download.samples.at(1).first <= now - window)
        download.samples.removeFirst();
    const QPair<qint64, qint64> first = download.samples.first();
    const qint64 span = now - first.first;
    download.speed = span >= 500 ? qMax<qint64>(0, (download.received - first.second) * 1000 / span) : -1;
}

void DownloadModel::sampleActive()
{
    for (int row = 0; row < m_downloads.size(); ++row) {
        Download& download = m_downloads[row];
        if (download.status != InProgress)
            continue;
        const qint64 speed = download.speed;
        sample(download);
        if (download.speed != speed)
            emit dataChanged(index(row), index(row), { SpeedRole });
    }
    updateTicking();
}

void DownloadModel::updateTicking()
{
    if (activeCount() == 0)
        m_tick->stop();
    else if (!m_tick->isActive())
        m_tick->start();
}

void DownloadModel::discard(const Download& download)
{
    if (!m_incoming.isEmpty() && download.path.startsWith(m_incoming + QLatin1Char('/')))
        QFile::remove(download.path);
}

void DownloadModel::report(int downloadId, int status, const QByteArray& json)
{
    const QJsonObject state = QJsonDocument::fromJson(json).object();
    auto update = [&](Download& download) {
        download.path = state.value(QStringLiteral("path")).toString();
        download.received = static_cast<qint64>(state.value(QStringLiteral("received")).toDouble());
        download.total = static_cast<qint64>(state.value(QStringLiteral("total")).toDouble(-1));
        download.error = state.value(QStringLiteral("error")).toString();
        download.status = status == LB_EMBED_DOWNLOAD_COMPLETED ? Completed
            : status == LB_EMBED_DOWNLOAD_CANCELLED             ? Cancelled
            : status == LB_EMBED_DOWNLOAD_FAILED                ? Failed
                                                                : InProgress;
        if (download.status == InProgress)
            sample(download);
        else {
            download.samples.clear();
            download.speed = -1;
        }
    };

    const int row = rowOf(downloadId);
    if (row >= 0) {
        Download& download = m_downloads[row];
        const bool wasActive = download.status == InProgress;
        update(download);
        if (wasActive && download.status == Completed)
            moveToDownloads(download);
        emit dataChanged(index(row), index(row));
        if (wasActive && download.status != InProgress) {
            emit activeCountChanged();
            emit finished(QFileInfo(download.path).fileName(), download.path, download.status == Completed);
        }
        updateTicking();
        return;
    }

    Download* known = unlisted(downloadId);
    if (!known) {
        // NB: The engine only reports downloads that start in this run.
        Download download;
        download.id = downloadId;
        download.url = state.value(QStringLiteral("url")).toString();
        update(download);
        if (takeStartedByUser(download.url)) {
            download.decision = Decision::Save;
            list(download);
            return;
        }
        if (download.status != InProgress) {
            discard(download);
            return;
        }
        m_unlisted.append(download);
        emit askingChanged();
        return;
    }

    const bool asked = known->decision == Decision::Asking && known->id == askingId();
    const qint64 total = known->total;
    update(*known);
    if (known->status == InProgress) {
        if (asked && known->total != total)
            emit askingChanged();
        return;
    }
    // A complete one waits for the answer. One that failed, or that the page or the user stopped, is gone.
    if (known->status == Completed && known->decision == Decision::Asking)
        return;
    discard(*known);
    for (int i = 0; i < m_unlisted.size(); ++i) {
        if (m_unlisted.at(i).id == downloadId) {
            m_unlisted.removeAt(i);
            break;
        }
    }
    if (asked)
        emit askingChanged();
}
