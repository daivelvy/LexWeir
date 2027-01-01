import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: drawer
    color: Theme.bgSidebar

    readonly property var vm: studio ? studio.traffic : null
    readonly property var trace: vm ? vm.selectedTrace : ({})
    readonly property bool hasSelection: Boolean(trace && trace.seq && trace.seq > 0)
    readonly property var stations: vm ? vm.metroStations : []
    readonly property var actions: vm ? vm.remediationActions : []

    Rectangle {
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        width: 1
        color: Theme.borderStrong
    }

    // Empty Drawer Placeholder
    Item {
        visible: !drawer.hasSelection
        anchors.fill: parent

        ColumnLayout {
            anchors.centerIn: parent
            width: parent.width - 48
            spacing: 8

            Text {
                text: "🚇"
                font.pixelSize: 28
                Layout.alignment: Qt.AlignHCenter
            }
            Text {
                text: "选择左侧任意请求查看决策地铁图"
                color: Theme.textPrimary
                font.pixelSize: 13
                font.weight: Font.DemiBold
                Layout.alignment: Qt.AlignHCenter
            }
            Text {
                text: "逐站可视化 L1B 入口识别、边界安检、四级信任围栏、思考档位钳位、凭证剥离与 SessionArena 物理擦除全链。"
                color: Theme.textMuted
                font.pixelSize: 12
                wrapMode: Text.WordWrap
                horizontalAlignment: Text.AlignHCenter
                Layout.fillWidth: true
            }
        }
    }

    ColumnLayout {
        visible: drawer.hasSelection
        anchors.fill: parent
        spacing: 0

        // Drawer Header
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 56

            ColumnLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 14
                anchors.topMargin: 9
                anchors.bottomMargin: 8
                spacing: 3

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    Text {
                        text: trace.agentName || "Agent"
                        color: Theme.textPrimary
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                    }

                    Text {
                        text: trace.id || ""
                        color: Theme.textMuted
                        font.family: Theme.fontMono
                        font.pixelSize: 12
                    }

                    Rectangle {
                        radius: 5
                        color: Theme.tierBg(trace.trustTier || "")
                        border.color: Theme.tierBorder(trace.trustTier || "")
                        implicitWidth: hdrTierText.implicitWidth + 12
                        implicitHeight: 19
                        Text {
                            id: hdrTierText
                            anchors.centerIn: parent
                            text: (trace.tierShortCode || "T?") + " " + (trace.tierDisplayName || "")
                            color: Theme.tierFg(trace.trustTier || "")
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                        }
                    }

                    Item { Layout.fillWidth: true }
                }

                Text {
                    text: trace.displayPath || ""
                    color: Theme.textMuted
                    font.family: Theme.fontMono
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                    Layout.fillWidth: true
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.border
            }
        }

        // Drawer Tab Bar (Tab 1: Why This Route? Metro Map | Tab 2: X-Ray reserved for parallel Issue)
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 36

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 16

                Item {
                    readonly property bool active: !vm || vm.drawerTab === "metro"
                    Layout.preferredWidth: tab1Lbl.implicitWidth + 4
                    Layout.fillHeight: true

                    Text {
                        id: tab1Lbl
                        anchors.centerIn: parent
                        text: "🚇 决策地铁图 (Why This Route?)"
                        color: parent.active ? Theme.accent : Theme.textSecondary
                        font.pixelSize: 12
                        font.weight: parent.active ? Font.DemiBold : Font.Normal
                    }
                    Rectangle {
                        visible: parent.active
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 2
                        color: Theme.accent
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: if (vm) vm.setDrawerTab("metro")
                    }
                }

                Item {
                    readonly property bool active: Boolean(vm && vm.drawerTab === "xray")
                    Layout.preferredWidth: tab2Lbl.implicitWidth + 4
                    Layout.fillHeight: true

                    Text {
                        id: tab2Lbl
                        anchors.centerIn: parent
                        text: "🔬 X-Ray 透视"
                        color: parent.active ? Theme.accent : Theme.textMuted
                        font.pixelSize: 12
                        font.weight: parent.active ? Font.DemiBold : Font.Normal
                    }
                    Rectangle {
                        visible: parent.active
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 2
                        color: Theme.accent
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: if (vm) vm.setDrawerTab("xray")
                    }
                }

                Item { Layout.fillWidth: true }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.border
            }
        }

        // Drawer Scrollable Body
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true

            // Tab 1: 6-Station Vertical Decision Metro Map
            ColumnLayout {
                visible: !vm || vm.drawerTab === "metro"
                width: Math.max(260, drawer.width - 30)
                x: 15
                y: 12
                spacing: 0

                Repeater {
                    model: drawer.stations
                    delegate: Item {
                        id: stationItem
                        required property var modelData
                        required property int index
                        readonly property string st: modelData.state || "ok"
                        readonly property bool isLast: index === drawer.stations.length - 1
                        Layout.fillWidth: true
                        implicitHeight: stationCard.implicitHeight + (isLast ? 14 : 12)

                        // Left Vertical Rail + Station Node
                        Item {
                            id: railCol
                            anchors.left: parent.left
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            width: 24

                            Rectangle {
                                id: nodeDot
                                anchors.top: parent.top
                                anchors.topMargin: 8
                                anchors.horizontalCenter: parent.horizontalCenter
                                width: 22
                                height: 22
                                radius: 11
                                color: {
                                    if (stationItem.st === "err") return Theme.redSoft
                                    if (stationItem.st === "warn") return Theme.amberSoft
                                    if (stationItem.st === "skip") return Theme.bgSurface2
                                    return Theme.greenSoft
                                }
                                border.width: 1.5
                                border.color: {
                                    if (stationItem.st === "err") return Theme.red
                                    if (stationItem.st === "warn") return Theme.amber
                                    if (stationItem.st === "skip") return Theme.borderStrong
                                    return Theme.green
                                }

                                Text {
                                    anchors.centerIn: parent
                                    font.pixelSize: 11
                                    font.weight: Font.Bold
                                    color: {
                                        if (stationItem.st === "err") return Theme.red
                                        if (stationItem.st === "warn") return Theme.amber
                                        if (stationItem.st === "skip") return Theme.textMuted
                                        return Theme.green
                                    }
                                    text: {
                                        if (stationItem.st === "ok") return "✓"
                                        if (stationItem.st === "err") return "✕"
                                        if (stationItem.st === "warn") return "!"
                                        return String(modelData.step || (index + 1))
                                    }
                                }
                            }

                            Rectangle {
                                visible: !stationItem.isLast
                                anchors.top: nodeDot.bottom
                                anchors.topMargin: 2
                                anchors.bottom: parent.bottom
                                anchors.horizontalCenter: parent.horizontalCenter
                                width: 2
                                color: stationItem.st === "err" ? Theme.redBorder : Theme.borderStrong
                            }
                        }

                        // Right Station Detail Card
                        Rectangle {
                            id: stationCard
                            anchors.left: railCol.right
                            anchors.leftMargin: 10
                            anchors.right: parent.right
                            anchors.top: parent.top
                            radius: 8
                            opacity: stationItem.st === "skip" ? 0.48 : 1.0
                            color: {
                                if (stationItem.st === "err") return "#14f87171"
                                if (stationItem.st === "warn") return "#10fbbf24"
                                return Theme.bgSurface
                            }
                            border.color: {
                                if (stationItem.st === "err") return Theme.redBorder
                                if (stationItem.st === "warn") return Theme.amberBorder
                                return Theme.border
                            }
                            implicitHeight: cardCol.implicitHeight + 16

                            ColumnLayout {
                                id: cardCol
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 8
                                spacing: 4

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Text {
                                        text: String(modelData.step || (index + 1)) + ". " + (modelData.title || "")
                                        color: stationItem.st === "err" ? Theme.redTextLight : Theme.textPrimary
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }

                                    Rectangle {
                                        radius: 4
                                        implicitWidth: Math.min(tagLbl.implicitWidth + 10, 148)
                                        implicitHeight: 18
                                        color: {
                                            if (stationItem.st === "err") return Theme.redSoft
                                            if (stationItem.st === "warn") return Theme.amberSoft
                                            if (stationItem.st === "ok") return Theme.greenSoft
                                            return Theme.bgSurface2
                                        }
                                        border.color: {
                                            if (stationItem.st === "err") return Theme.redBorder
                                            if (stationItem.st === "warn") return Theme.amberBorder
                                            if (stationItem.st === "ok") return Theme.greenBorder
                                            return Theme.border
                                        }

                                        Text {
                                            id: tagLbl
                                            anchors.fill: parent
                                            anchors.leftMargin: 5
                                            anchors.rightMargin: 5
                                            verticalAlignment: Text.AlignVCenter
                                            elide: Text.ElideRight
                                            text: modelData.tag || ""
                                            font.family: Theme.fontMono
                                            font.pixelSize: 10
                                            color: {
                                                if (stationItem.st === "err") return Theme.red
                                                if (stationItem.st === "warn") return Theme.amber
                                                if (stationItem.st === "ok") return Theme.green
                                                return Theme.textMuted
                                            }
                                        }
                                    }
                                }

                                Text {
                                    text: modelData.description || ""
                                    color: stationItem.st === "err" ? Theme.redTextLight : Theme.textSecondary
                                    font.pixelSize: 12
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                }
                            }
                        }
                    }
                }
            }

            // Tab 2: Explicit Out-of-Scope Placeholder (delivered by parallel X-Ray UI Issue)
            ColumnLayout {
                visible: Boolean(vm && vm.drawerTab === "xray")
                width: Math.max(260, drawer.width - 30)
                x: 15
                y: 16
                spacing: 10

                Rectangle {
                    Layout.fillWidth: true
                    radius: 8
                    color: Theme.greenSoft
                    border.color: Theme.greenBorder
                    implicitHeight: zeroPlainLbl.implicitHeight + 18

                    Text {
                        id: zeroPlainLbl
                        anchors.fill: parent
                        anchors.margins: 9
                        text: "🔒 零明文安全红线已锁死：Studio 仅消费 ControlPlaneClient 脱敏元数据，绝不直连 RocksDB 或回传真实源代码/密钥原文。"
                        color: "#a7f3d0"
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    radius: 8
                    color: Theme.bgSurface
                    border.color: Theme.border
                    implicitHeight: xrayHintCol.implicitHeight + 24

                    ColumnLayout {
                        id: xrayHintCol
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 6

                        Text {
                            text: "🔬 X-Ray 透视面板（由并行 MVP 1.1 任务交付）"
                            color: Theme.textPrimary
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }
                        Text {
                            text: "本请求已剥离下游敏感头（仅头名）：" + ((trace.strippedHeaders && trace.strippedHeaders.length > 0) ? trace.strippedHeaders.join(", ") : "无")
                            color: Theme.textSecondary
                            font.family: Theme.fontMono
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                        Button {
                            text: "← 返回决策地铁图"
                            onClicked: if (vm) vm.setDrawerTab("metro")
                            contentItem: Text {
                                text: parent.text
                                color: Theme.accentText
                                font.pixelSize: 12
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 6
                                implicitWidth: 128
                                implicitHeight: 28
                                color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                border.color: Theme.borderStrong
                            }
                        }
                    }
                }
            }
        }

        // Bottom One-Click Remediation Playbook Bar
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: footCol.implicitHeight + 18
            color: "#11141d"

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 1
                color: Theme.border
            }

            ColumnLayout {
                id: footCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 10
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    Text {
                        text: "rev #" + (trace.policyRev || 0) + " · " + (trace.id || "")
                        color: Theme.textMuted
                        font.family: Theme.fontMono
                        font.pixelSize: 11
                    }

                    Item { Layout.fillWidth: true }

                    RowLayout {
                        spacing: 6

                        Repeater {
                            model: drawer.actions
                            delegate: Button {
                                required property var modelData
                                enabled: Boolean(modelData.enabled)
                                text: modelData.label || ""
                                ToolTip.visible: hovered && Boolean(modelData.disabledReason && modelData.disabledReason.length > 0)
                                ToolTip.text: modelData.disabledReason || ""
                                onClicked: if (vm) vm.executeRemediationAction(modelData.id || "")

                                contentItem: Text {
                                    text: parent.text
                                    font.pixelSize: 11
                                    font.weight: (modelData.style === "primary") ? Font.DemiBold : Font.Medium
                                    opacity: parent.enabled ? 1.0 : 0.45
                                    color: {
                                        if (!parent.enabled) return Theme.textMuted
                                        if (modelData.style === "primary") return "#091124"
                                        if (modelData.style === "amber") return Theme.amber
                                        if (modelData.style === "danger") return Theme.red
                                        return Theme.textPrimary
                                    }
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }

                                background: Rectangle {
                                    radius: 6
                                    implicitHeight: 26
                                    implicitWidth: contentItem.implicitWidth + 14
                                    color: {
                                        if (!parent.enabled) return Theme.bgSurface2
                                        if (modelData.style === "primary") return parent.hovered ? "#739eff" : Theme.accent
                                        if (modelData.style === "amber") return parent.hovered ? "#38fbbf24" : Theme.amberSoft
                                        if (modelData.style === "danger") return parent.hovered ? "#38f87171" : Theme.redSoft
                                        return parent.hovered ? Theme.bgHover : Theme.bgSurface2
                                    }
                                    border.color: {
                                        if (!parent.enabled) return Theme.border
                                        if (modelData.style === "primary") return Theme.accent
                                        if (modelData.style === "amber") return Theme.amberBorder
                                        if (modelData.style === "danger") return Theme.redBorder
                                        return Theme.borderStrong
                                    }
                                }
                            }
                        }
                    }
                }

                // Inline hint when offline or locked
                Text {
                    visible: Boolean((studio && !studio.connected) || (vm && vm.offlineSnapshot))
                    text: "⚠️ 离线快照态：一键止血写操作已自动置灰，重连 lexweird 后恢复。"
                    color: Theme.amber
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }
        }
    }
}
