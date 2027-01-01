import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: trafficPage

    readonly property var vm: studio ? studio.traffic : null
    readonly property bool isOffline: Boolean((studio && !studio.connected) || (vm && vm.offlineSnapshot))

    readonly property var statusPills: [
        { id: "all", label: "全部" },
        { id: "blocked", label: "仅拦截" },
        { id: "failover_429", label: "429 接管" },
        { id: "confidential", label: "含脱敏 / 围栏" },
        { id: "slow", label: "慢请求 >2s" }
    ]

    readonly property var agentOptions: [
        { id: "all", label: "全部 Agent" },
        { id: "claude", label: "Claude Code" },
        { id: "zcode", label: "ZCode" },
        { id: "codex", label: "Codex CLI" },
        { id: "gemini", label: "Gemini CLI" },
        { id: "default", label: "Default" }
    ]

    function indexOfAgent(agentId) {
        for (var i = 0; i < agentOptions.length; ++i) {
            if (agentOptions[i].id === agentId) return i
        }
        return 0
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Top Filter & Stream Control Toolbar (wraps cleanly at 1120x720 with 465px drawer)
        Rectangle {
            Layout.fillWidth: true
            color: Theme.bgSidebar
            implicitHeight: toolbarCol.implicitHeight + 18

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.border
            }

            ColumnLayout {
                id: toolbarCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 10
                spacing: 8

                // Row 1: Stream Live/Paused/Disconnected + Quick Filter Pills
                Flow {
                    Layout.fillWidth: true
                    spacing: 6

                    // Live / Paused / Disconnected Offline Snapshot indicator button
                    Button {
                        enabled: !trafficPage.isOffline
                        text: {
                            if (trafficPage.isOffline) return "⚠️ Disconnected · 显示离线快照"
                            return (vm && vm.liveStreaming) ? "● Live 实时滚动" : "⏸ 已暂停"
                        }
                        onClicked: if (vm) vm.toggleLiveStreaming()
                        contentItem: Text {
                            text: parent.text
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                            color: {
                                if (trafficPage.isOffline) return Theme.amber
                                return (vm && vm.liveStreaming) ? Theme.green : Theme.textSecondary
                            }
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitHeight: 26
                            implicitWidth: contentItem.implicitWidth + 16
                            color: {
                                if (trafficPage.isOffline) return Theme.amberSoft
                                return (vm && vm.liveStreaming) ? Theme.greenSoft : Theme.bgSurface2
                            }
                            border.color: {
                                if (trafficPage.isOffline) return Theme.amberBorder
                                return (vm && vm.liveStreaming) ? Theme.greenBorder : Theme.borderStrong
                            }
                        }
                    }

                    // Demo trace injector (visible only in Mock mode)
                    Button {
                        visible: Boolean(vm && vm.isMockMode)
                        enabled: !trafficPage.isOffline
                        text: "+ 模拟流量"
                        onClicked: if (vm) vm.injectSimulatedTrace()
                        contentItem: Text {
                            text: parent.text
                            color: parent.enabled ? "#091124" : Theme.textMuted
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitHeight: 26
                            implicitWidth: 74
                            color: parent.enabled ? (parent.hovered ? "#739eff" : Theme.accent) : Theme.bgSurface2
                        }
                    }

                    Repeater {
                        model: trafficPage.statusPills
                        delegate: Rectangle {
                            required property var modelData
                            readonly property bool active: vm && vm.statusFilter === modelData.id
                            radius: 13
                            implicitHeight: 26
                            implicitWidth: pillLbl.implicitWidth + 16
                            color: active ? Theme.accentSoft : (pillMouse.containsMouse ? Theme.bgHover : Theme.bgSurface)
                            border.color: active ? Theme.accent : Theme.border

                            Text {
                                id: pillLbl
                                anchors.centerIn: parent
                                text: modelData.label
                                color: active ? Theme.accentText : Theme.textSecondary
                                font.pixelSize: 11
                                font.weight: active ? Font.DemiBold : Font.Normal
                            }

                            MouseArea {
                                id: pillMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: if (vm) vm.setStatusFilter(modelData.id)
                            }
                        }
                    }
                }

                // Row 2: Agent Filter + Group by Session + Hide Synthetic + Engineering Micro-Badges
                Flow {
                    Layout.fillWidth: true
                    spacing: 6

                    ComboBox {
                        id: agentCombo
                        implicitWidth: 132
                        implicitHeight: 26
                        model: trafficPage.agentOptions
                        textRole: "label"
                        currentIndex: vm ? trafficPage.indexOfAgent(vm.agentFilter) : 0
                        onActivated: function(idx) {
                            if (vm) vm.setAgentFilter(trafficPage.agentOptions[idx].id)
                        }
                        contentItem: Text {
                            leftPadding: 8
                            rightPadding: 24
                            text: agentCombo.displayText
                            color: Theme.textPrimary
                            font.pixelSize: 11
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                        }
                        background: Rectangle {
                            radius: 6
                            color: Theme.bgInput
                            border.color: agentCombo.activeFocus ? Theme.accent : Theme.border
                        }
                        delegate: ItemDelegate {
                            required property var modelData
                            width: agentCombo.width
                            contentItem: Text {
                                text: modelData.label
                                color: Theme.textPrimary
                                font.pixelSize: 11
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                color: highlighted ? Theme.bgHover : Theme.bgSurface
                            }
                        }
                    }

                    // Flat vs Group by Session toggle
                    Button {
                        text: (vm && vm.groupBySession) ? "✓ 按会话折叠" : "按请求平铺"
                        onClicked: if (vm) vm.toggleGroupBySession()
                        contentItem: Text {
                            text: parent.text
                            color: (vm && vm.groupBySession) ? "#091124" : Theme.textSecondary
                            font.pixelSize: 11
                            font.weight: (vm && vm.groupBySession) ? Font.DemiBold : Font.Normal
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitHeight: 26
                            implicitWidth: 88
                            color: (vm && vm.groupBySession)
                                   ? Theme.accent
                                   : (parent.hovered ? Theme.bgHover : Theme.bgSurface)
                            border.color: (vm && vm.groupBySession) ? Theme.accent : Theme.border
                        }
                    }

                    // Hide Synthetic Self-Test toggle
                    Button {
                        text: (vm && vm.hideSynthetic) ? "✓ 已隐藏自检" : "隐藏自检流量"
                        onClicked: if (vm) vm.toggleHideSynthetic()
                        contentItem: Text {
                            text: parent.text
                            color: (vm && vm.hideSynthetic) ? Theme.indigoText : Theme.textSecondary
                            font.pixelSize: 11
                            font.weight: (vm && vm.hideSynthetic) ? Font.DemiBold : Font.Normal
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitHeight: 26
                            implicitWidth: 88
                            color: (vm && vm.hideSynthetic)
                                   ? Theme.indigoSoft
                                   : (parent.hovered ? Theme.bgHover : Theme.bgSurface)
                            border.color: (vm && vm.hideSynthetic) ? Theme.indigoBorder : Theme.border
                        }
                    }

                    // Engineering telemetry micro-badge: p99 · 0-heap · FIFO
                    Rectangle {
                        radius: 6
                        implicitHeight: 26
                        implicitWidth: engLbl.implicitWidth + 14
                        color: "#1234d399"
                        border.color: "#3834d399"
                        Text {
                            id: engLbl
                            anchors.centerIn: parent
                            text: vm
                                  ? ("⚡ p99 " + vm.p99LatencyText + " · 0-heap · " + vm.fifoUsageText)
                                  : "⚡ p99 0.14ms · 0-heap · FIFO 0/2000"
                            color: Theme.green
                            font.family: Theme.fontMono
                            font.pixelSize: 11
                        }
                    }
                }
            }
        }

        // Loading Skeleton / Progress Bar (non-blocking; TopBar Kill Switch stays active)
        Rectangle {
            visible: Boolean(vm && vm.loading)
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? 30 : 0
            color: Theme.accentSoft

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                spacing: 8
                Text {
                    text: "⏳ 正在拉取脱敏流量摘要（不阻塞紧急断流 Kill Switch）..."
                    color: Theme.accentText
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }
        }

        // Enterprise · Managed Team Aggregated Notice Banner
        Rectangle {
            visible: Boolean(studio && studio.enterpriseMode)
            Layout.fillWidth: true
            Layout.margins: 10
            Layout.bottomMargin: 2
            radius: 8
            color: Theme.indigoSoft
            border.color: Theme.indigoBorder
            implicitHeight: entBannerText.implicitHeight + 14

            Text {
                id: entBannerText
                anchors.fill: parent
                anchors.margins: 7
                text: "🏢 Enterprise · Managed 团队聚合流 — 展示脱敏路由元数据与成员标识（@member），严守零源码原文跨机传输，越权写操作已锁定。"
                color: Theme.indigoText
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }
        }

        // Main Waterfall Content Area (Empty State vs Virtualized ListView)
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            // Empty State Guide
            Rectangle {
                visible: Boolean(vm && !vm.loading && vm.visibleRowCount === 0)
                anchors.centerIn: parent
                width: Math.min(parent.width - 36, 400)
                implicitHeight: emptyCol.implicitHeight + 36
                radius: 10
                color: Theme.bgSurface
                border.color: Theme.border

                ColumnLayout {
                    id: emptyCol
                    anchors.fill: parent
                    anchors.margins: 18
                    spacing: 10

                    Text {
                        text: "📡"
                        font.pixelSize: 28
                        Layout.alignment: Qt.AlignHCenter
                    }

                    Text {
                        text: "当前筛选条件下暂无安检流量"
                        color: Theme.textPrimary
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                        Layout.alignment: Qt.AlignHCenter
                    }

                    Text {
                        text: "启动一次红蓝自检或通过 lexweir wrap 运行你的 Coding Agent，即可实时观察四级信任围栏与决策地铁图。"
                        color: Theme.textSecondary
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                        horizontalAlignment: Text.AlignHCenter
                        Layout.fillWidth: true
                    }

                    Flow {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        spacing: 8

                        Button {
                            text: "🛡️ 启动 60 秒红蓝自检"
                            onClicked: if (vm) vm.triggerEmptyStateSelfTest()
                            contentItem: Text {
                                text: parent.text
                                color: Theme.green
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 6
                                implicitHeight: 28
                                implicitWidth: contentItem.implicitWidth + 18
                                color: parent.hovered ? "#3034d399" : Theme.greenSoft
                                border.color: Theme.greenBorder
                            }
                        }

                        Button {
                            text: "📋 复制 lexweir wrap 命令"
                            onClicked: if (vm) vm.copyDefaultWrapCommand()
                            contentItem: Text {
                                text: parent.text
                                color: Theme.textPrimary
                                font.pixelSize: 11
                                font.weight: Font.Medium
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 6
                                implicitHeight: 28
                                implicitWidth: contentItem.implicitWidth + 18
                                color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                border.color: Theme.borderStrong
                            }
                        }

                        Button {
                            visible: Boolean(vm && vm.isMockMode && !trafficPage.isOffline)
                            text: "+ 注入演示流量"
                            onClicked: if (vm) vm.injectSimulatedTrace()
                            contentItem: Text {
                                text: parent.text
                                color: "#091124"
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 6
                                implicitHeight: 28
                                implicitWidth: contentItem.implicitWidth + 18
                                color: parent.hovered ? "#739eff" : Theme.accent
                            }
                        }
                    }
                }
            }

            // Virtualized 60fps Waterfall ListView
            ListView {
                id: waterfallList
                visible: Boolean(vm && vm.visibleRowCount > 0)
                anchors.fill: parent
                anchors.margins: 10
                spacing: 6
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: vm ? vm.listModel : null

                ScrollBar.vertical: ScrollBar {
                    policy: ScrollBar.AsNeeded
                }

                footer: Item {
                    width: waterfallList.width
                    height: (vm && vm.hasMoreHistory && !trafficPage.isOffline) ? 40 : 8
                    Button {
                        visible: Boolean(vm && vm.hasMoreHistory && !trafficPage.isOffline)
                        anchors.centerIn: parent
                        text: "加载更早历史流量..."
                        onClicked: if (vm) vm.loadMoreHistory()
                        contentItem: Text {
                            text: parent.text
                            color: Theme.textSecondary
                            font.pixelSize: 11
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitWidth: 148
                            implicitHeight: 28
                            color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                            border.color: Theme.border
                        }
                    }
                }

                delegate: Item {
                    id: rowDelegate
                    required property var rowData
                    required property string rowKind
                    width: waterfallList.width
                    height: (rowKind === "session_header") ? sessionHeaderBox.implicitHeight : traceCard.implicitHeight

                    // Session Group Header Row (when groupBySession == true)
                    Rectangle {
                        id: sessionHeaderBox
                        visible: rowDelegate.rowKind === "session_header"
                        width: parent.width
                        implicitHeight: 30
                        radius: 6
                        color: sessionMouse.containsMouse ? Theme.bgSurface2 : Theme.bgSidebar
                        border.color: Theme.border

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            spacing: 6

                            Text {
                                text: Boolean(rowData.collapsed) ? "▸" : "▾"
                                color: Theme.textSecondary
                                font.pixelSize: 11
                            }
                            Text {
                                text: "💬 " + (rowData.sessionId || "")
                                color: Theme.accentText
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }
                            Text {
                                text: "· " + (rowData.agentName || "") + (rowData.member ? (" · @" + rowData.member) : "")
                                color: Theme.textSecondary
                                font.pixelSize: 11
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Rectangle {
                                visible: (rowData.blockedCount || 0) > 0
                                radius: 4
                                color: Theme.redSoft
                                border.color: Theme.redBorder
                                implicitWidth: blkCntText.implicitWidth + 8
                                implicitHeight: 17
                                Text {
                                    id: blkCntText
                                    anchors.centerIn: parent
                                    text: (rowData.blockedCount || 0) + " 拦截"
                                    color: Theme.red
                                    font.pixelSize: 10
                                }
                            }
                            Text {
                                text: (rowData.turnCount || 0) + " 轮 · " + ((rowData.totalTokens || 0) / 1000.0).toFixed(1) + "k tok"
                                color: Theme.textMuted
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                            }
                        }

                        MouseArea {
                            id: sessionMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: if (vm) vm.toggleSessionCollapsed(rowData.sessionId || "")
                        }
                    }

                    // Individual Request Trace Waterfall Card
                    Rectangle {
                        id: traceCard
                        visible: rowDelegate.rowKind === "trace"
                        readonly property bool isSelected: Boolean(vm && vm.selectedSeq === rowData.seq)
                        readonly property string stKind: rowData.statusKind || "ok"
                        width: parent.width
                        implicitHeight: traceCol.implicitHeight + 16
                        radius: 8
                        clip: true
                        color: isSelected
                               ? "#185b8cff"
                               : (traceMouse.containsMouse ? "#1e2332" : Theme.bgSurface)
                        border.color: isSelected ? Theme.accent : (traceMouse.containsMouse ? Theme.borderStrong : Theme.border)

                        // Left 3.5px Status Color Strip
                        Rectangle {
                            anchors.left: parent.left
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            width: 4
                            color: {
                                if (traceCard.stKind === "block") return Theme.red
                                if (traceCard.stKind === "failover") return Theme.amber
                                if (traceCard.stKind === "audit") return Theme.blue
                                return Theme.green
                            }
                        }

                        ColumnLayout {
                            id: traceCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.leftMargin: 12
                            anchors.rightMargin: 10
                            anchors.topMargin: 8
                            spacing: 6

                            // Top Row: Timestamp + Agent + Member + Tier + Mini Latency Gantt Bar (0 clipping at 1120px)
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 5

                                Text {
                                    text: rowData.time || "--:--:--.---"
                                    color: Theme.textMuted
                                    font.family: Theme.fontMono
                                    font.pixelSize: 11
                                }

                                // Agent Badge
                                Rectangle {
                                    radius: 4
                                    color: Theme.bgSurface2
                                    border.color: Theme.border
                                    implicitWidth: agentBadgeLbl.implicitWidth + 10
                                    implicitHeight: 18
                                    Text {
                                        id: agentBadgeLbl
                                        anchors.centerIn: parent
                                        text: rowData.agentName || ""
                                        color: Theme.textSecondary
                                        font.pixelSize: 10
                                    }
                                }

                                // Trust Tier Short Pill
                                Rectangle {
                                    radius: 4
                                    color: Theme.tierBg(rowData.trustTier || "")
                                    border.color: Theme.tierBorder(rowData.trustTier || "")
                                    implicitWidth: tierShortLbl.implicitWidth + 10
                                    implicitHeight: 18
                                    Text {
                                        id: tierShortLbl
                                        anchors.centerIn: parent
                                        text: rowData.tierShortCode || "T?"
                                        color: Theme.tierFg(rowData.trustTier || "")
                                        font.pixelSize: 10
                                        font.weight: Font.Bold
                                    }
                                }

                                // Enterprise Member Badge
                                Rectangle {
                                    visible: Boolean(rowData.member && rowData.member.length > 0)
                                    Layout.maximumWidth: 92
                                    radius: 4
                                    color: Theme.indigoSoft
                                    border.color: Theme.indigoBorder
                                    implicitWidth: Math.min(memLbl.implicitWidth + 8, 92)
                                    implicitHeight: 18
                                    Text {
                                        id: memLbl
                                        anchors.fill: parent
                                        anchors.leftMargin: 4
                                        anchors.rightMargin: 4
                                        verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideRight
                                        text: "@" + (rowData.member || "")
                                        color: Theme.indigoText
                                        font.pixelSize: 10
                                    }
                                }

                                Item { Layout.fillWidth: true }

                                // Mini Latency Gantt Bar (Gateway µs + Upstream TTFT + Streaming)
                                Rectangle {
                                    Layout.preferredWidth: 64
                                    Layout.preferredHeight: 7
                                    radius: 4
                                    color: Theme.bgInput
                                    border.color: Theme.border
                                    clip: true

                                    Rectangle {
                                        visible: traceCard.stKind === "block"
                                        anchors.fill: parent
                                        color: Theme.red
                                    }

                                    Row {
                                        visible: traceCard.stKind !== "block"
                                        anchors.fill: parent
                                        Rectangle {
                                            width: Math.max(3, Math.round(parent.width * (rowData.ganttGwPct || 4) / 100.0))
                                            height: parent.height
                                            color: Theme.accent
                                        }
                                        Rectangle {
                                            width: Math.round(parent.width * (rowData.ganttTtftPct || 40) / 100.0)
                                            height: parent.height
                                            color: Theme.slate
                                        }
                                        Rectangle {
                                            width: Math.max(0, parent.width - x)
                                            height: parent.height
                                            color: Theme.green
                                        }
                                    }
                                }

                                Text {
                                    text: rowData.durationLabel || "0ms"
                                    color: traceCard.stKind === "block" ? Theme.red : Theme.textSecondary
                                    font.family: Theme.fontMono
                                    font.pixelSize: 11
                                    horizontalAlignment: Text.AlignRight
                                    Layout.preferredWidth: 46
                                }
                            }

                            // Bottom Row: Status Chip + Failover/Upstream Chain + Badges + Gateway µs
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6

                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 5

                                    // Status Chip
                                    Rectangle {
                                        radius: 4
                                        implicitWidth: Math.min(statusChipLbl.implicitWidth + 10, 210)
                                        implicitHeight: 18
                                        color: {
                                            if (traceCard.stKind === "block") return Theme.redSoft
                                            if (traceCard.stKind === "failover") return Theme.amberSoft
                                            if (traceCard.stKind === "audit") return Theme.blueSoft
                                            return Theme.greenSoft
                                        }
                                        border.color: {
                                            if (traceCard.stKind === "block") return Theme.redBorder
                                            if (traceCard.stKind === "failover") return Theme.amberBorder
                                            if (traceCard.stKind === "audit") return Theme.blueBorder
                                            return Theme.greenBorder
                                        }
                                        Text {
                                            id: statusChipLbl
                                            anchors.fill: parent
                                            anchors.leftMargin: 5
                                            anchors.rightMargin: 5
                                            verticalAlignment: Text.AlignVCenter
                                            elide: Text.ElideRight
                                            font.family: Theme.fontMono
                                            font.pixelSize: 10
                                            color: {
                                                if (traceCard.stKind === "block") return Theme.red
                                                if (traceCard.stKind === "failover") return Theme.amber
                                                if (traceCard.stKind === "audit") return Theme.blue
                                                return Theme.green
                                            }
                                            text: {
                                                if (traceCard.stKind === "block") {
                                                    return (rowData.httpStatus || 400) + " " + (rowData.rejectCode || "blocked")
                                                }
                                                if (traceCard.stKind === "failover") return "200 · 429切池"
                                                if (traceCard.stKind === "audit") return "200 · AuditOnly"
                                                return "200 OK"
                                            }
                                        }
                                    }

                                    // Failover chain: failoverFrom ✕429 → upstream
                                    Row {
                                        spacing: 4
                                        height: 18
                                        Text {
                                            visible: Boolean(rowData.failoverFromUpstream && rowData.failoverFromUpstream.length > 0)
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: rowData.failoverFromUpstream || ""
                                            color: Theme.amber
                                            font.family: Theme.fontMono
                                            font.pixelSize: 11
                                            font.strikeout: true
                                        }
                                        Text {
                                            visible: Boolean(rowData.failoverFromUpstream && rowData.failoverFromUpstream.length > 0)
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: "✕429 →"
                                            color: Theme.amber
                                            font.family: Theme.fontMono
                                            font.pixelSize: 11
                                        }
                                        Text {
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: rowData.upstreamId || "-"
                                            color: Theme.textPrimary
                                            font.family: Theme.fontMono
                                            font.pixelSize: 11
                                            font.weight: Font.DemiBold
                                        }
                                    }

                                    // Cross-protocol bridge badge
                                    Rectangle {
                                        visible: Boolean(rowData.crossProtocol)
                                        radius: 4
                                        color: Theme.blueSoft
                                        border.color: Theme.blueBorder
                                        implicitWidth: protoLbl.implicitWidth + 8
                                        implicitHeight: 17
                                        Text {
                                            id: protoLbl
                                            anchors.centerIn: parent
                                            text: (rowData.ingressProto || "") + " → " + (rowData.egressProto || "")
                                            color: Theme.blue
                                            font.pixelSize: 10
                                        }
                                    }

                                    // Effort clamping badge
                                    Rectangle {
                                        visible: Boolean(rowData.effortClamped)
                                        radius: 4
                                        color: Theme.purpleSoft
                                        border.color: Theme.purpleBorder
                                        implicitWidth: effLbl.implicitWidth + 8
                                        implicitHeight: 17
                                        Text {
                                            id: effLbl
                                            anchors.centerIn: parent
                                            text: "🧠 " + (rowData.effortIn || "") + "→" + (rowData.effortOut || "")
                                            color: Theme.purple
                                            font.pixelSize: 10
                                        }
                                    }

                                    // Secret Vault badge
                                    Rectangle {
                                        visible: (rowData.secretsVaulted || 0) > 0
                                        radius: 4
                                        color: Theme.greenSoft
                                        border.color: Theme.greenBorder
                                        implicitWidth: vaultLbl.implicitWidth + 8
                                        implicitHeight: 17
                                        Text {
                                            id: vaultLbl
                                            anchors.centerIn: parent
                                            text: "⚡ 脱敏 ×" + (rowData.secretsVaulted || 0)
                                            color: Theme.green
                                            font.pixelSize: 10
                                        }
                                    }

                                    // Confidential fence badge
                                    Rectangle {
                                        visible: Boolean(rowData.confidentialSummary && rowData.confidentialSummary.length > 0)
                                        radius: 4
                                        color: traceCard.stKind === "block" ? Theme.redSoft : Theme.amberSoft
                                        border.color: traceCard.stKind === "block" ? Theme.redBorder : Theme.amberBorder
                                        implicitWidth: Math.min(confLbl.implicitWidth + 8, 175)
                                        implicitHeight: 17
                                        Text {
                                            id: confLbl
                                            anchors.fill: parent
                                            anchors.leftMargin: 4
                                            anchors.rightMargin: 4
                                            verticalAlignment: Text.AlignVCenter
                                            elide: Text.ElideRight
                                            text: "🛡️ " + (rowData.confidentialSummary || "")
                                            color: traceCard.stKind === "block" ? Theme.red : Theme.amber
                                            font.pixelSize: 10
                                        }
                                    }

                                    // Synthetic self-test badge
                                    Rectangle {
                                        visible: Boolean(rowData.syntheticSelfTest)
                                        radius: 4
                                        color: Theme.indigoSoft
                                        border.color: Theme.indigoBorder
                                        implicitWidth: synLbl.implicitWidth + 8
                                        implicitHeight: 17
                                        Text {
                                            id: synLbl
                                            anchors.centerIn: parent
                                            text: "🧪 红蓝自检"
                                            color: Theme.indigoText
                                            font.pixelSize: 10
                                        }
                                    }
                                }

                                Text {
                                    text: "gw " + (rowData.gatewayOverheadUs || 0) + "µs"
                                    color: Theme.textMuted
                                    font.family: Theme.fontMono
                                    font.pixelSize: 10
                                    Layout.alignment: Qt.AlignBottom
                                    Layout.preferredWidth: implicitWidth
                                }
                            }
                        }

                        MouseArea {
                            id: traceMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: if (vm) vm.selectTraceBySeq(rowData.seq)
                        }
                    }
                }
            }
        }
    }
}
