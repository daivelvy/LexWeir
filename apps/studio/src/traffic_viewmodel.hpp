#pragma once

#include "control_plane_client.hpp"
#include "studio_types.hpp"

#include <QAbstractListModel>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <cstddef>
#include <deque>
#include <functional>
#include <vector>

namespace lexweir::studio {

struct TrafficHostCallbacks {
  std::function<ControlPlaneClient*()> activeClient;
  std::function<bool()> isEnterpriseMode;
  std::function<bool()> isConnected;
  std::function<bool()> isAuditOnly;
  std::function<bool()> isAuditOnlyLocked;
  std::function<bool(const QString& upstreamId)> isUpstreamLocked;
  std::function<void(const QString& error)> onTransportDisconnected;
  std::function<bool(bool enabled, int durationMinutes)> onSetAuditOnly;
  std::function<bool()> onToggleKillSwitch;
  std::function<void(const QString& agentId)> onJumpAgentRoute;
  std::function<void(const QString& upstreamId)> onJumpUpstreamPool;
  std::function<bool(const QString& upstreamId)> onProbeUpstream;
  std::function<void(const QString& agentId)> onCopyWrapCommand;
  std::function<void(const QString& message)> onShowToast;
};

// Virtualized Qt list model powering the 60fps waterfall ListView.
// Supports both flat trace rows (rowKind="trace") and collapsible session headers
// (rowKind="session_header") without copying the full ring buffer into JS.
class TrafficListModel final : public QAbstractListModel {
  Q_OBJECT

 public:
  enum Roles {
    RowDataRole = Qt::UserRole + 1,
    RowKindRole,
    SeqRole,
    SessionIdRole,
  };

  explicit TrafficListModel(QObject* parent = nullptr);

  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index,
                              int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

  void replaceRows(std::vector<QVariantMap> rows);
  [[nodiscard]] const std::vector<QVariantMap>& rows() const noexcept { return rows_; }

 private:
  std::vector<QVariantMap> rows_;
};

// ViewModel for the MVP 1.1 Real-Time Security Traffic Waterfall &
// 6-Station "Why This Route?" Decision Metro Map.
// Enforces a strict 2,000-entry ring buffer cap and 100ms frame coalescing throttle.
class TrafficViewModel final : public QObject {
  Q_OBJECT

  Q_PROPERTY(QAbstractListModel* listModel READ listModel CONSTANT)
  Q_PROPERTY(bool liveStreaming READ liveStreaming NOTIFY stateChanged)
  Q_PROPERTY(bool loading READ loading NOTIFY stateChanged)
  Q_PROPERTY(bool offlineSnapshot READ offlineSnapshot NOTIFY stateChanged)
  Q_PROPERTY(QString lastError READ lastError NOTIFY stateChanged)
  Q_PROPERTY(QString statusFilter READ statusFilter NOTIFY stateChanged)
  Q_PROPERTY(QString agentFilter READ agentFilter NOTIFY stateChanged)
  Q_PROPERTY(bool groupBySession READ groupBySession NOTIFY stateChanged)
  Q_PROPERTY(bool hideSynthetic READ hideSynthetic NOTIFY stateChanged)
  Q_PROPERTY(quint64 selectedSeq READ selectedSeq NOTIFY selectionChanged)
  Q_PROPERTY(QVariantMap selectedTrace READ selectedTrace NOTIFY selectionChanged)
  Q_PROPERTY(QVariantList metroStations READ metroStations NOTIFY selectionChanged)
  Q_PROPERTY(QVariantList remediationActions READ remediationActions NOTIFY selectionChanged)
  Q_PROPERTY(QString drawerTab READ drawerTab NOTIFY selectionChanged)

  Q_PROPERTY(int bufferedCount READ bufferedCount NOTIFY stateChanged)
  Q_PROPERTY(int maxBufferCapacity READ maxBufferCapacity CONSTANT)
  Q_PROPERTY(int visibleRowCount READ visibleRowCount NOTIFY stateChanged)
  Q_PROPERTY(int visibleTraceCount READ visibleTraceCount NOTIFY stateChanged)
  Q_PROPERTY(int blockedCount READ blockedCount NOTIFY stateChanged)
  Q_PROPERTY(int failoverCount READ failoverCount NOTIFY stateChanged)
  Q_PROPERTY(int sessionCount READ sessionCount NOTIFY stateChanged)
  Q_PROPERTY(bool hasMoreHistory READ hasMoreHistory NOTIFY stateChanged)
  Q_PROPERTY(quint64 gatewayOverheadP99Us READ gatewayOverheadP99Us NOTIFY stateChanged)
  Q_PROPERTY(QString p99LatencyText READ p99LatencyText NOTIFY stateChanged)
  Q_PROPERTY(quint64 droppedTraceCount READ droppedTraceCount NOTIFY stateChanged)
  Q_PROPERTY(QString fifoUsageText READ fifoUsageText NOTIFY stateChanged)
  Q_PROPERTY(QString latestBlockedSummary READ latestBlockedSummary NOTIFY stateChanged)
  Q_PROPERTY(QString latestBlockedTime READ latestBlockedTime NOTIFY stateChanged)
  Q_PROPERTY(quint64 latestBlockedSeq READ latestBlockedSeq NOTIFY stateChanged)
  Q_PROPERTY(QString activeTrustTier READ activeTrustTier NOTIFY stateChanged)
  Q_PROPERTY(QVariantList throughputSparkline READ throughputSparkline NOTIFY stateChanged)
  Q_PROPERTY(bool isMockMode READ isMockMode NOTIFY stateChanged)

 public:
  static constexpr std::size_t kMaxRingBufferSize = 2000;
  static constexpr int kThrottleIntervalMs = 100;
  static constexpr int kDefaultPollIntervalMs = 1500;
  static constexpr quint64 kSlowRequestThresholdMs = 2000;

  explicit TrafficViewModel(TrafficHostCallbacks callbacks,
                            QObject* parent = nullptr);

  // Property getters
  [[nodiscard]] QAbstractListModel* listModel() noexcept { return &listModel_; }
  [[nodiscard]] bool liveStreaming() const noexcept { return liveStreaming_; }
  [[nodiscard]] bool loading() const noexcept { return loading_; }
  [[nodiscard]] bool offlineSnapshot() const noexcept { return offlineSnapshot_; }
  [[nodiscard]] QString lastError() const { return lastError_; }
  [[nodiscard]] QString statusFilter() const { return statusFilter_; }
  [[nodiscard]] QString agentFilter() const { return agentFilter_; }
  [[nodiscard]] bool groupBySession() const noexcept { return groupBySession_; }
  [[nodiscard]] bool hideSynthetic() const noexcept { return hideSynthetic_; }
  [[nodiscard]] quint64 selectedSeq() const noexcept { return selectedSeq_; }
  [[nodiscard]] QVariantMap selectedTrace() const;
  [[nodiscard]] QVariantList metroStations() const;
  [[nodiscard]] QVariantList remediationActions() const;
  [[nodiscard]] QString drawerTab() const { return drawerTab_; }

  [[nodiscard]] int bufferedCount() const noexcept {
    return static_cast<int>(ringBuffer_.size());
  }
  [[nodiscard]] int maxBufferCapacity() const noexcept {
    return static_cast<int>(kMaxRingBufferSize);
  }
  [[nodiscard]] int visibleRowCount() const noexcept {
    return listModel_.rowCount();
  }
  [[nodiscard]] int visibleTraceCount() const noexcept {
    return visibleTraceCount_;
  }
  [[nodiscard]] int blockedCount() const noexcept;
  [[nodiscard]] int failoverCount() const noexcept;
  [[nodiscard]] int sessionCount() const noexcept { return sessionCount_; }
  [[nodiscard]] bool hasMoreHistory() const noexcept { return hasMoreHistory_; }
  [[nodiscard]] quint64 gatewayOverheadP99Us() const noexcept {
    return gatewayOverheadP99Us_;
  }
  [[nodiscard]] QString p99LatencyText() const;
  [[nodiscard]] quint64 droppedTraceCount() const noexcept {
    return droppedTraceCount_;
  }
  [[nodiscard]] QString fifoUsageText() const;
  [[nodiscard]] QString latestBlockedSummary() const;
  [[nodiscard]] QString latestBlockedTime() const;
  [[nodiscard]] quint64 latestBlockedSeq() const noexcept;
  [[nodiscard]] QString activeTrustTier() const;
  [[nodiscard]] QVariantList throughputSparkline() const;
  [[nodiscard]] bool isMockMode() const noexcept;

  // Synchronization hooks from StudioController
  void syncHostSnapshotMetrics(quint64 p99Us, quint64 droppedTraces, bool connected);
  void handleHostModeChanged();
  void handleHostStateChanged();
  void setAutoPollActive(bool active);

  // Ring-buffer & throttle API (also exercised directly by unit tests)
  void enqueueIncomingTraces(std::vector<TrafficTraceItem> batch);
  void flushPendingTraces();
  [[nodiscard]] int coalescedFlushCount() const noexcept {
    return coalescedFlushCount_;
  }
  [[nodiscard]] const std::deque<TrafficTraceItem>& ringBuffer() const noexcept {
    return ringBuffer_;
  }
  [[nodiscard]] QVariantList sessionSummaries() const;
  [[nodiscard]] QVariantList filteredTraceMaps() const;

  // QML & QtTest invokables
  Q_INVOKABLE void refreshTraffic(bool clearExisting = false);
  Q_INVOKABLE void loadMoreHistory();
  Q_INVOKABLE void setLiveStreaming(bool enabled);
  Q_INVOKABLE void toggleLiveStreaming();
  Q_INVOKABLE void setStatusFilter(const QString& filter);
  Q_INVOKABLE void setAgentFilter(const QString& agent);
  Q_INVOKABLE void setGroupBySession(bool grouped);
  Q_INVOKABLE void toggleGroupBySession();
  Q_INVOKABLE void setHideSynthetic(bool hide);
  Q_INVOKABLE void toggleHideSynthetic();
  Q_INVOKABLE void toggleSessionCollapsed(const QString& sessionId);
  Q_INVOKABLE void selectTraceBySeq(quint64 seq);
  Q_INVOKABLE void setDrawerTab(const QString& tab);
  Q_INVOKABLE bool executeRemediationAction(const QString& actionId);
  Q_INVOKABLE void injectSimulatedTrace();
  Q_INVOKABLE void triggerEmptyStateSelfTest();
  Q_INVOKABLE void copyDefaultWrapCommand();

 signals:
  void stateChanged();
  void selectionChanged();

 private:
  [[nodiscard]] const TrafficTraceItem* findTraceBySeq(quint64 seq) const noexcept;
  [[nodiscard]] bool hostConnected() const noexcept;
  [[nodiscard]] bool hostEnterpriseMode() const noexcept;
  void mergeBatchIntoRingBuffer(std::vector<TrafficTraceItem> batch,
                                bool clearBeforeMerge = false);
  void rebuildVisibleModel();

  TrafficHostCallbacks callbacks_;
  TrafficListModel listModel_;

  std::deque<TrafficTraceItem> ringBuffer_;
  std::vector<TrafficTraceItem> pendingIncoming_;
  QTimer throttleTimer_;
  QTimer pollTimer_;
  int coalescedFlushCount_{0};

  bool liveStreaming_{true};
  bool autoPollActive_{false};
  bool loading_{false};
  bool offlineSnapshot_{false};
  QString lastError_;

  QString statusFilter_{QStringLiteral("all")};
  QString agentFilter_{QStringLiteral("all")};
  bool groupBySession_{false};
  bool hideSynthetic_{false};
  QSet<QString> collapsedSessions_;

  quint64 selectedSeq_{0};
  QString drawerTab_{QStringLiteral("metro")};

  int visibleTraceCount_{0};
  int sessionCount_{0};
  quint64 nextAfterSeq_{0};
  bool hasMoreHistory_{false};
  quint64 gatewayOverheadP99Us_{140};
  quint64 droppedTraceCount_{0};
};

}  // namespace lexweir::studio
