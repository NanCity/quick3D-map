#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <atomic>
#include <memory>

class QNetworkReply;

class PlaceSearch : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QVariantList results READ results NOTIFY resultsChanged)
public:
    explicit PlaceSearch(QObject *parent = nullptr, bool persistentCache = true);
    ~PlaceSearch() override;
    void setApiKey(const QString &key);
    bool busy() const;
    QString status() const;
    QVariantList results() const;
    Q_INVOKABLE void search(const QString &text, double latitude, double longitude);
    Q_INVOKABLE void searchInRegion(const QString &text, const QString &regionCode);
    Q_INVOKABLE void searchMapLabels(const QString &text, const QString &database, double latitude, double longitude);
    Q_INVOKABLE void cancel();
signals:
    void changed();
    void resultsChanged();
private:
    void request(const QString &query, quint64 revision, const QString &regionCode = QString(),
                 QVariantList localResults = QVariantList(), QVariantList cachedResults = QVariantList());
    void publish(const QVariantList &results, const QString &status);
    void saveCache();
    QNetworkAccessManager _network;
    QPointer<QNetworkReply> _reply;
    std::shared_ptr<std::atomic_bool> _localCancelled;
    QHash<QString, QVariantList> _cache;
    QElapsedTimer _lastRequest;
    QString _apiKey;
    QString _status;
    QVariantList _results;
    quint64 _revision = 0;
    bool _busy = false;
};
