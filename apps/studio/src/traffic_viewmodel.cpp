#include "traffic_viewmodel.hpp"

#include "mock_control_plane_client.hpp"

#include <algorithm>
#include <array>
#include <unordered_map>

namespace lexweir::studio {

TrafficListModel::TrafficListModel(QObject* parent) : QAbstractListModel(parent) {}

int TrafficListModel::rowCount(const QModelIndex& parent) const {
  if (parent.isValid()) {
    return 0;
  }
  return static_cast<int>(rows_.size());
}

QVariant TrafficListModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() < 0 ||
      static_cast<std::size_t>(index.row()) >= rows_.size()) {
    return {};
  }
  const QVariantMap& row = rows_[static_cast<std::size_t>(index.row())];
  switch (role) {
    case RowDataRole:
      return row;
    case RowKindRole:
      return row.value(QStringLiteral("rowKind"));
    case SeqRole:
      return row.value(QStringLiteral("seq"));
    case SessionIdRole:
      return row.value(QStringLiteral("sessionId"));
    default:
      return {};
  }
}

QHash<int, QByteArray> TrafficListModel::roleNames() const {
  return {
      {RowDataRole, "rowData"},
      {RowKindRole, "rowKind"},
      {SeqRole, "seq"},
      {SessionIdRole, "sessionId"},
  };
}

void TrafficListModel::replaceRows(std::vector<QVariantMap> rows) {
  beginResetModel();
  rows_ = std::move(rows);
  endResetModel();
}

TrafficViewModel::TrafficViewModel(TrafficHostCallbacks callbacks, QObject* parent)
    : QObject(parent), callbacks_(std::move(callbacks)), listModel_(this) {
  throttleTimer_.setSingleShot(true);
  throttleTimer_.setInterval(kThrottleIntervalMs);
  connect(&throttleTimer_, &QTimer::timeout, this, &TrafficViewModel::flushPendingTraces);

  pollTimer_.setSingleShot(false);
  pollTimer_.setInterval(kDefaultPollIntervalMs);
  connect(&pollTimer_, &QTimer::timeout, this, [this]() {
    if (liveStreaming_ && autoPollActive_ && !loading_) {
      refreshTraffic(/*clearExisting=*/false);
    }
  });
}

bool TrafficViewModel::hostConnected() const noexcept {
  return callbacks_.isConnected ? callbacks_.isConnected() : !offlineSnapshot_;
}

bool TrafficViewModel::hostEnterpriseMode() const noexcept {
  return callbacks_.isEnterpriseMode ? callbacks_.isEnterpriseMode() : false;
}

bool TrafficViewModel::isMockMode() const noexcept {
  ControlPlaneClient* client =
      callbacks_.activeClient ? callbacks_.activeClient() : nullptr;
  return dynamic_cast<MockControlPlaneClient*>(client) != nullptr;
}

const TrafficTraceItem* TrafficViewModel::findTraceBySeq(quint64 seq) const noexcept {
  if (seq == 0) {
    return nullptr;
  }
  for (const auto& t : ringBuffer_) {
    if (t.seq == seq) {
      return &t;
    }
  }
  return nullptr;
}

QVariantMap TrafficViewModel::selectedTrace() const {
  const auto* t = findTraceBySeq(selectedSeq_);
  if (t == nullptr) {
    return {};
  }
  return t->toVariantMap(hostEnterpriseMode());
}

QVariantList TrafficViewModel::metroStations() const {
  const auto* t = findTraceBySeq(selectedSeq_);
  if (t == nullptr) {
    return {};
  }
  const auto stations = buildDecisionMetroMap(*t);
  QVariantList out;
  out.reserve(static_cast<qsizetype>(stations.size()));
  for (const auto& st : stations) {
    out.append(st.toVariantMap());
  }
  return out;
}

QVariantList TrafficViewModel::remediationActions() const {
  const auto* t = findTraceBySeq(selectedSeq_);
  if (t == nullptr) {
    return {};
  }
  const bool enterprise = hostEnterpriseMode();
  const bool connected = hostConnected() && !offlineSnapshot_;
  const bool auditOnly = callbacks_.isAuditOnly ? callbacks_.isAuditOnly() : false;
  const bool auditOnlyLocked =
      callbacks_.isAuditOnlyLocked ? callbacks_.isAuditOnlyLocked() : enterprise;
  const QString primaryId =
      t->failoverFromUpstream.isEmpty() ? t->upstreamId : t->failoverFromUpstream;
  const bool upLocked =
      callbacks_.isUpstreamLocked ? callbacks_.isUpstreamLocked(primaryId) : false;

  const auto actions = buildRemediationActions(
      *t, enterprise, connected, auditOnly, auditOnlyLocked, upLocked);
  QVariantList out;
  out.reserve(static_cast<qsizetype>(actions.size()));
  for (const auto& act : actions) {
    out.append(act.toVariantMap());
  }
  return out;
}

int TrafficViewModel::blockedCount() const noexcept {
  int count = 0;
  for (const auto& t : ringBuffer_) {
    if (hideSynthetic_ && t.syntheticSelfTest) {
      continue;
    }
    if (t.statusKind() == QLatin1String("block")) {
      ++count;
    }
  }
  return count;
}

int TrafficViewModel::failoverCount() const noexcept {
  int count = 0;
  for (const auto& t : ringBuffer_) {
    if (hideSynthetic_ && t.syntheticSelfTest) {
      continue;
    }
    if (t.statusKind() == QLatin1String("failover")) {
      ++count;
    }
  }
  return count;
}

QString TrafficViewModel::p99LatencyText() const {
  if (gatewayOverheadP99Us_ == 0 && !ringBuffer_.empty()) {
    std::vector<quint64> samples;
    samples.reserve(ringBuffer_.size());
    for (const auto& t : ringBuffer_) {
      if (t.gatewayOverheadUs > 0) {
        samples.push_back(t.gatewayOverheadUs);
      }
    }
    if (!samples.empty()) {
      std::sort(samples.begin(), samples.end());
      const std::size_t idx =
          std::min(samples.size() - 1, (samples.size() * 99) / 100);
      return QStringLiteral("%1ms")
          .arg(static_cast<double>(samples[idx]) / 1000.0, 0, 'f', 2);
    }
  }
  return QStringLiteral("%1ms")
      .arg(static_cast<double>(gatewayOverheadP99Us_) / 1000.0, 0, 'f', 2);
}

QString TrafficViewModel::fifoUsageText() const {
  const double pct =
      (static_cast<double>(ringBuffer_.size()) / static_cast<double>(kMaxRingBufferSize)) *
      100.0;
  if (droppedTraceCount_ > 0) {
    return QStringLiteral("FIFO %1/%2 (%3% · 丢弃 %4)")
        .arg(ringBuffer_.size())
        .arg(kMaxRingBufferSize)
        .arg(pct, 0, 'f', 0)
        .arg(droppedTraceCount_);
  }
  return QStringLiteral("FIFO %1/%2 (%3%)")
      .arg(ringBuffer_.size())
      .arg(kMaxRingBufferSize)
      .arg(pct, 0, 'f', 0);
}

QString TrafficViewModel::latestBlockedSummary() const {
  for (const auto& t : ringBuffer_) {
    if (t.statusKind() == QLatin1String("block")) {
      const QString code =
          t.rejectCode.isEmpty()
              ? QStringLiteral("HTTP %1").arg(t.effectiveHttpStatus())
              : t.rejectCode;
      return QStringLiteral("%1 · %2").arg(t.agentDisplayName(), code);
    }
  }
  return QStringLiteral("暂无拦截记录");
}

QString TrafficViewModel::latestBlockedTime() const {
  for (const auto& t : ringBuffer_) {
    if (t.statusKind() == QLatin1String("block")) {
      return t.formattedTime();
    }
  }
  return QStringLiteral("无");
}

quint64 TrafficViewModel::latestBlockedSeq() const noexcept {
  for (const auto& t : ringBuffer_) {
    if (t.statusKind() == QLatin1String("block")) {
      return t.seq;
    }
  }
  return 0;
}

QString TrafficViewModel::activeTrustTier() const {
  for (const auto& t : ringBuffer_) {
    if (t.allowed && !t.trustTier.isEmpty()) {
      return t.trustTier;
    }
  }
  if (!ringBuffer_.empty() && !ringBuffer_.front().trustTier.isEmpty()) {
    return ringBuffer_.front().trustTier;
  }
  return QStringLiteral("enterprise_zdr");
}

QVariantList TrafficViewModel::throughputSparkline() const {
  // Deterministic 12-bar pulse sparkline derived from recent buffered traffic latencies.
  static constexpr std::array<int, 12> kBaseline = {
      24, 42, 36, 58, 76, 46, 52, 84, 64, 40, 70, 56};
  std::array<int, 12> bars = kBaseline;
  if (!ringBuffer_.empty()) {
    const std::size_t n = std::min<std::size_t>(ringBuffer_.size(), 12);
    for (std::size_t i = 0; i < n; ++i) {
      const auto& t = ringBuffer_[n - 1 - i];
      const int scaled =
          t.statusKind() == QLatin1String("block")
              ? 92
              : std::clamp(
                    static_cast<int>(25 + (t.totalMs / 55) + (t.gatewayOverheadUs / 12)),
                    18,
                    96);
      bars[12 - n + i] = scaled;
    }
  }
  QVariantList out;
  out.reserve(12);
  for (int h : bars) {
    out.append(h);
  }
  return out;
}

void TrafficViewModel::syncHostSnapshotMetrics(quint64 p99Us,
                                               quint64 droppedTraces,
                                               bool connected) {
  if (p99Us > 0) {
    gatewayOverheadP99Us_ = p99Us;
  }
  droppedTraceCount_ = droppedTraces;
  offlineSnapshot_ = !connected;
  emit stateChanged();
  emit selectionChanged();
}

void TrafficViewModel::handleHostModeChanged() {
  collapsedSessions_.clear();
  nextAfterSeq_ = 0;
  hasMoreHistory_ = false;
  refreshTraffic(/*clearExisting=*/true);
}

void TrafficViewModel::handleHostStateChanged() {
  offlineSnapshot_ = !hostConnected();
  rebuildVisibleModel();
  emit stateChanged();
  emit selectionChanged();
}

void TrafficViewModel::setAutoPollActive(bool active) {
  autoPollActive_ = active;
  if (autoPollActive_ && liveStreaming_) {
    if (!pollTimer_.isActive()) {
      pollTimer_.start();
    }
  } else {
    pollTimer_.stop();
  }
}

void TrafficViewModel::enqueueIncomingTraces(std::vector<TrafficTraceItem> batch) {
  if (batch.empty()) {
    return;
  }
  pendingIncoming_.reserve(pendingIncoming_.size() + batch.size());
  for (auto& item : batch) {
    pendingIncoming_.push_back(std::move(item));
  }
  if (!throttleTimer_.isActive()) {
    throttleTimer_.start();
  }
}

void TrafficViewModel::flushPendingTraces() {
  throttleTimer_.stop();
  if (pendingIncoming_.empty()) {
    return;
  }
  std::vector<TrafficTraceItem> batch;
  batch.swap(pendingIncoming_);
  ++coalescedFlushCount_;
  mergeBatchIntoRingBuffer(std::move(batch), /*clearBeforeMerge=*/false);
}

void TrafficViewModel::mergeBatchIntoRingBuffer(std::vector<TrafficTraceItem> batch,
                                                bool clearBeforeMerge) {
  std::unordered_map<quint64, TrafficTraceItem> bySeq;
  if (!clearBeforeMerge) {
    bySeq.reserve(ringBuffer_.size() + batch.size());
    for (auto& existing : ringBuffer_) {
      bySeq.insert_or_assign(existing.seq, std::move(existing));
    }
  } else {
    bySeq.reserve(batch.size());
  }

  for (auto& incoming : batch) {
    if (incoming.seq == 0) {
      continue;
    }
    if (incoming.sessionId.isEmpty()) {
      incoming.sessionId = synthesizeTrafficSessionId(
          incoming.agent, incoming.policyRev, incoming.timestampUnixMs);
    }
    bySeq.insert_or_assign(incoming.seq, std::move(incoming));
  }

  std::vector<TrafficTraceItem> merged;
  merged.reserve(bySeq.size());
  for (auto& kv : bySeq) {
    merged.push_back(std::move(kv.second));
  }
  // Newest-first ordering by seq descending.
  std::sort(merged.begin(), merged.end(), [](const TrafficTraceItem& a, const TrafficTraceItem& b) {
    return a.seq > b.seq;
  });

  // Strict ring-buffer invariant: hard cap at kMaxRingBufferSize (2,000), evicting oldest entries.
  if (merged.size() > kMaxRingBufferSize) {
    merged.resize(kMaxRingBufferSize);
  }

  ringBuffer_.assign(std::make_move_iterator(merged.begin()),
                     std::make_move_iterator(merged.end()));

  rebuildVisibleModel();
  emit stateChanged();
  emit selectionChanged();
}

void TrafficViewModel::rebuildVisibleModel() {
  TrafficQueryParams filterParams;
  filterParams.agentFilter = agentFilter_;
  filterParams.statusFilter = statusFilter_;
  filterParams.hideSynthetic = hideSynthetic_;
  filterParams.slowThresholdMs = kSlowRequestThresholdMs;

  const bool enterprise = hostEnterpriseMode();
  std::vector<const TrafficTraceItem*> matched;
  matched.reserve(ringBuffer_.size());
  for (const auto& t : ringBuffer_) {
    if (trafficTraceMatchesFilter(t, filterParams)) {
      matched.push_back(&t);
    }
  }
  visibleTraceCount_ = static_cast<int>(matched.size());

  // Maintain stable selection when current trace stays visible; otherwise select newest matched.
  bool selectedStillVisible = false;
  for (const auto* t : matched) {
    if (t->seq == selectedSeq_) {
      selectedStillVisible = true;
      break;
    }
  }
  if (!selectedStillVisible) {
    selectedSeq_ = matched.empty() ? 0 : matched.front()->seq;
  }

  std::vector<QVariantMap> rows;
  if (!groupBySession_) {
    sessionCount_ = 0;
    rows.reserve(matched.size());
    for (const auto* t : matched) {
      rows.push_back(t->toVariantMap(enterprise));
    }
  } else {
    struct SessionBucket {
      QString sessionId;
      QString agent;
      QString agentName;
      QString member;
      quint64 totalTokens{0};
      int blockedCount{0};
      int failoverCount{0};
      std::vector<const TrafficTraceItem*> items;
    };

    std::vector<SessionBucket> buckets;
    std::unordered_map<std::string, std::size_t> bucketIndex;
    for (const auto* t : matched) {
      const QString sid = t->sessionId.isEmpty()
                              ? synthesizeTrafficSessionId(
                                    t->agent, t->policyRev, t->timestampUnixMs)
                              : t->sessionId;
      const std::string key = sid.toStdString();
      auto it = bucketIndex.find(key);
      if (it == bucketIndex.end()) {
        const std::size_t idx = buckets.size();
        bucketIndex.emplace(key, idx);
        SessionBucket b;
        b.sessionId = sid;
        b.agent = t->agent;
        b.agentName = t->agentDisplayName();
        b.member = enterprise ? t->member : QString();
        buckets.push_back(std::move(b));
        it = bucketIndex.find(key);
      }
      auto& bucket = buckets[it->second];
      bucket.items.push_back(t);
      const quint64 tok =
          (t->totalTokens > 0) ? t->totalTokens : (t->promptTokens + t->completionTokens);
      bucket.totalTokens += tok;
      if (t->statusKind() == QLatin1String("block")) {
        ++bucket.blockedCount;
      } else if (t->statusKind() == QLatin1String("failover")) {
        ++bucket.failoverCount;
      }
    }

    sessionCount_ = static_cast<int>(buckets.size());
    rows.reserve(buckets.size() + matched.size());
    for (const auto& b : buckets) {
      const bool collapsed = collapsedSessions_.contains(b.sessionId);
      QVariantMap hdr;
      hdr.insert(QStringLiteral("rowKind"), QStringLiteral("session_header"));
      hdr.insert(QStringLiteral("seq"), quint64{0});
      hdr.insert(QStringLiteral("sessionId"), b.sessionId);
      hdr.insert(QStringLiteral("agent"), b.agent);
      hdr.insert(QStringLiteral("agentName"), b.agentName);
      hdr.insert(QStringLiteral("member"), b.member);
      hdr.insert(QStringLiteral("turnCount"), static_cast<int>(b.items.size()));
      hdr.insert(QStringLiteral("totalTokens"), static_cast<qulonglong>(b.totalTokens));
      hdr.insert(QStringLiteral("blockedCount"), b.blockedCount);
      hdr.insert(QStringLiteral("failoverCount"), b.failoverCount);
      hdr.insert(QStringLiteral("collapsed"), collapsed);
      rows.push_back(std::move(hdr));

      if (!collapsed) {
        for (const auto* t : b.items) {
          rows.push_back(t->toVariantMap(enterprise));
        }
      }
    }
  }

  listModel_.replaceRows(std::move(rows));
}

QVariantList TrafficViewModel::sessionSummaries() const {
  QVariantList out;
  for (const auto& row : listModel_.rows()) {
    if (row.value(QStringLiteral("rowKind")).toString() ==
        QLatin1String("session_header")) {
      out.append(row);
    }
  }
  return out;
}

QVariantList TrafficViewModel::filteredTraceMaps() const {
  QVariantList out;
  for (const auto& row : listModel_.rows()) {
    if (row.value(QStringLiteral("rowKind")).toString() == QLatin1String("trace")) {
      out.append(row);
    }
  }
  return out;
}

void TrafficViewModel::refreshTraffic(bool clearExisting) {
  ControlPlaneClient* client =
      callbacks_.activeClient ? callbacks_.activeClient() : nullptr;
  if (client == nullptr) {
    offlineSnapshot_ = true;
    lastError_ = QStringLiteral("ControlPlaneClient 未初始化");
    emit stateChanged();
    emit selectionChanged();
    return;
  }

  // Flush any queued incremental traces first so buffer stays consistent.
  if (!clearExisting && !pendingIncoming_.empty()) {
    flushPendingTraces();
  } else if (clearExisting) {
    throttleTimer_.stop();
    pendingIncoming_.clear();
  }

  loading_ = true;
  emit stateChanged();

  TrafficQueryParams params;
  params.agentFilter = agentFilter_;
  params.statusFilter = statusFilter_;
  params.hideSynthetic = hideSynthetic_;
  params.afterSeq = 0;
  params.limit = 200;
  params.slowThresholdMs = kSlowRequestThresholdMs;

  const TrafficQueryOutcome res = client->queryTrafficList(params);
  loading_ = false;

  if (!res.ok) {
    if (res.transportError) {
      offlineSnapshot_ = true;
      lastError_ = res.errorMessage.isEmpty()
                       ? QStringLiteral("lexweird 控制面连接已断开")
                       : res.errorMessage;
      // Degraded contract: KEEP existing ringBuffer_ offline snapshot intact!
      if (callbacks_.onTransportDisconnected) {
        callbacks_.onTransportDisconnected(lastError_);
      }
      rebuildVisibleModel();
    } else {
      lastError_ = res.errorMessage;
    }
    emit stateChanged();
    emit selectionChanged();
    return;
  }

  offlineSnapshot_ = false;
  lastError_.clear();
  droppedTraceCount_ = res.droppedTraceCount;
  nextAfterSeq_ = res.nextAfterSeq;
  hasMoreHistory_ = res.hasMore;
  mergeBatchIntoRingBuffer(res.items, clearExisting);
}

void TrafficViewModel::loadMoreHistory() {
  if (!hasMoreHistory_ || nextAfterSeq_ == 0 || loading_) {
    return;
  }
  ControlPlaneClient* client =
      callbacks_.activeClient ? callbacks_.activeClient() : nullptr;
  if (client == nullptr) {
    return;
  }

  loading_ = true;
  emit stateChanged();

  TrafficQueryParams params;
  params.agentFilter = agentFilter_;
  params.statusFilter = statusFilter_;
  params.hideSynthetic = hideSynthetic_;
  params.afterSeq = nextAfterSeq_;
  params.limit = 100;
  params.slowThresholdMs = kSlowRequestThresholdMs;

  const TrafficQueryOutcome res = client->queryTrafficList(params);
  loading_ = false;
  if (!res.ok) {
    if (res.transportError) {
      offlineSnapshot_ = true;
      lastError_ = res.errorMessage;
      if (callbacks_.onTransportDisconnected) {
        callbacks_.onTransportDisconnected(lastError_);
      }
    }
    emit stateChanged();
    emit selectionChanged();
    return;
  }

  offlineSnapshot_ = false;
  lastError_.clear();
  droppedTraceCount_ = res.droppedTraceCount;
  nextAfterSeq_ = res.nextAfterSeq;
  hasMoreHistory_ = res.hasMore;
  mergeBatchIntoRingBuffer(res.items, /*clearBeforeMerge=*/false);
}

void TrafficViewModel::setLiveStreaming(bool enabled) {
  if (liveStreaming_ == enabled) {
    return;
  }
  liveStreaming_ = enabled;
  if (liveStreaming_ && autoPollActive_) {
    if (!pollTimer_.isActive()) {
      pollTimer_.start();
    }
    refreshTraffic(/*clearExisting=*/false);
  } else {
    pollTimer_.stop();
  }
  emit stateChanged();
}

void TrafficViewModel::toggleLiveStreaming() {
  setLiveStreaming(!liveStreaming_);
}

void TrafficViewModel::setStatusFilter(const QString& filter) {
  const QString norm = filter.trimmed().toLower();
  const QString canonical =
      (norm == QLatin1String("block") || norm == QLatin1String("blocked"))
          ? QStringLiteral("blocked")
          : ((norm == QLatin1String("failover") || norm == QLatin1String("429") ||
              norm == QLatin1String("failover_429"))
                 ? QStringLiteral("failover_429")
                 : ((norm == QLatin1String("secret") || norm == QLatin1String("confidential"))
                        ? QStringLiteral("confidential")
                        : (norm == QLatin1String("slow") ? QStringLiteral("slow")
                                                         : QStringLiteral("all"))));
  if (statusFilter_ == canonical) {
    return;
  }
  statusFilter_ = canonical;
  rebuildVisibleModel();
  emit stateChanged();
  emit selectionChanged();
  if (hostConnected() && !offlineSnapshot_) {
    refreshTraffic(/*clearExisting=*/false);
  }
}

void TrafficViewModel::setAgentFilter(const QString& agent) {
  const QString norm = agent.trimmed().toLower();
  const QString canonical = norm.isEmpty() ? QStringLiteral("all") : norm;
  if (agentFilter_ == canonical) {
    return;
  }
  agentFilter_ = canonical;
  rebuildVisibleModel();
  emit stateChanged();
  emit selectionChanged();
  if (hostConnected() && !offlineSnapshot_) {
    refreshTraffic(/*clearExisting=*/false);
  }
}

void TrafficViewModel::setGroupBySession(bool grouped) {
  if (groupBySession_ == grouped) {
    return;
  }
  groupBySession_ = grouped;
  rebuildVisibleModel();
  emit stateChanged();
}

void TrafficViewModel::toggleGroupBySession() {
  setGroupBySession(!groupBySession_);
}

void TrafficViewModel::setHideSynthetic(bool hide) {
  if (hideSynthetic_ == hide) {
    return;
  }
  hideSynthetic_ = hide;
  rebuildVisibleModel();
  emit stateChanged();
  emit selectionChanged();
}

void TrafficViewModel::toggleHideSynthetic() {
  setHideSynthetic(!hideSynthetic_);
}

void TrafficViewModel::toggleSessionCollapsed(const QString& sessionId) {
  if (sessionId.isEmpty()) {
    return;
  }
  if (collapsedSessions_.contains(sessionId)) {
    collapsedSessions_.remove(sessionId);
  } else {
    collapsedSessions_.insert(sessionId);
  }
  rebuildVisibleModel();
  emit stateChanged();
}

void TrafficViewModel::selectTraceBySeq(quint64 seq) {
  if (selectedSeq_ == seq) {
    return;
  }
  if (seq != 0 && findTraceBySeq(seq) == nullptr) {
    return;
  }
  selectedSeq_ = seq;
  emit selectionChanged();
}

void TrafficViewModel::setDrawerTab(const QString& tab) {
  const QString next =
      (tab == QLatin1String("xray")) ? QStringLiteral("xray")
                                     : QStringLiteral("metro");
  if (drawerTab_ == next) {
    return;
  }
  drawerTab_ = next;
  emit selectionChanged();
}

bool TrafficViewModel::executeRemediationAction(const QString& actionId) {
  if (!hostConnected() || offlineSnapshot_) {
    if (callbacks_.onShowToast) {
      callbacks_.onShowToast(
          QStringLiteral("ControlPlane 已断连，离线快照不可执行一键止血操作"));
    }
    return false;
  }

  const auto* t = findTraceBySeq(selectedSeq_);
  if (t == nullptr) {
    return false;
  }

  if (actionId == QLatin1String("enable_audit_only_15m")) {
    return callbacks_.onSetAuditOnly ? callbacks_.onSetAuditOnly(true, 15) : false;
  }
  if (actionId == QLatin1String("disable_audit_only")) {
    return callbacks_.onSetAuditOnly ? callbacks_.onSetAuditOnly(false, 0) : false;
  }
  if (actionId == QLatin1String("resume_gateway")) {
    return callbacks_.onToggleKillSwitch ? callbacks_.onToggleKillSwitch() : false;
  }
  if (actionId == QLatin1String("jump_agent_route")) {
    if (callbacks_.onJumpAgentRoute) {
      const QString normAgent =
          (t->agent == QLatin1String("openai_generic") || t->agent.isEmpty())
              ? QStringLiteral("default")
              : t->agent;
      callbacks_.onJumpAgentRoute(normAgent);
      return true;
    }
    return false;
  }
  if (actionId == QLatin1String("jump_pool_weight")) {
    const QString targetUp =
        t->failoverFromUpstream.isEmpty() ? t->upstreamId : t->failoverFromUpstream;
    if (callbacks_.onJumpUpstreamPool && !targetUp.isEmpty() &&
        targetUp != QLatin1String("-")) {
      callbacks_.onJumpUpstreamPool(targetUp);
      return true;
    }
    return false;
  }
  if (actionId == QLatin1String("probe_upstream")) {
    const QString targetUp = t->upstreamId;
    if (callbacks_.onProbeUpstream && !targetUp.isEmpty() &&
        targetUp != QLatin1String("-")) {
      return callbacks_.onProbeUpstream(targetUp);
    }
    return false;
  }
  return false;
}

void TrafficViewModel::injectSimulatedTrace() {
  ControlPlaneClient* client =
      callbacks_.activeClient ? callbacks_.activeClient() : nullptr;
  auto* mockClient = dynamic_cast<MockControlPlaneClient*>(client);
  if (mockClient == nullptr) {
    if (callbacks_.onShowToast) {
      callbacks_.onShowToast(
          QStringLiteral("当前已连接真实 lexweird：请通过 lexweir wrap 启动 Agent 产生真实流量"));
    }
    return;
  }
  if (!hostConnected() || offlineSnapshot_) {
    if (callbacks_.onShowToast) {
      callbacks_.onShowToast(QStringLiteral("ControlPlane 已断连，无法注入新流量"));
    }
    return;
  }
  const TrafficTraceItem item = mockClient->appendSimulatedTrace();
  mergeBatchIntoRingBuffer({item}, /*clearBeforeMerge=*/false);
  selectTraceBySeq(item.seq);
  if (callbacks_.onShowToast) {
    callbacks_.onShowToast(
        QStringLiteral("已捕获新流量 req_%1 (%2 · HTTP %3)")
            .arg(item.seq)
            .arg(item.agentDisplayName())
            .arg(item.effectiveHttpStatus()));
  }
}

void TrafficViewModel::triggerEmptyStateSelfTest() {
  if (callbacks_.onShowToast) {
    callbacks_.onShowToast(QStringLiteral(
        "60 秒红蓝安全自检页由并行 MVP 1.1 任务交付；可先复制 lexweir wrap 命令或注入模拟流量体验实时瀑布流"));
  }
}

void TrafficViewModel::copyDefaultWrapCommand() {
  if (callbacks_.onCopyWrapCommand) {
    const QString targetAgent =
        (agentFilter_ != QLatin1String("all") && !agentFilter_.isEmpty())
            ? agentFilter_
            : QStringLiteral("claude");
    callbacks_.onCopyWrapCommand(targetAgent);
  }
}

}  // namespace lexweir::studio
