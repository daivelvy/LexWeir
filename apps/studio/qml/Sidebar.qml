import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: sidebar
    color: Theme.bgSidebar

    readonly property var trafficVmRef: studio ? studio.traffic : null

    Rectangle {
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        width: 1
        color: Theme.border
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 10
        spacing: 4

        Text {
            text: "MVP 1.1 实时观测面"
            color: Theme.textMuted
            font.pixelSize: 11
            font.weight: Font.DemiBold
            leftPadding: 10
            topPadding: 6
            bottomPadding: 4
        }

        // Active Nav: Real-Time Security Traffic Waterfall
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            radius: 8
            color: (studio && studio.activePage === "traffic")
                   ? Theme.accentSoft
                   : (trafficHover.containsMouse ? Theme.bgSurface : "transparent")

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                spacing: 6

                Text {
                    text: "📡 实时安检流量"
                    color: (studio && studio.activePage === "traffic") ? Theme.accentText : Theme.textSecondary
                    font.pixelSize: 12
                    font.weight: (studio && studio.activePage === "traffic") ? Font.DemiBold : Font.Medium
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }

                Rectangle {
                    readonly property int blk: trafficVmRef ? trafficVmRef.blockedCount : 0
                    radius: 9
                    color: blk > 0 ? Theme.redSoft : Theme.greenSoft
                    implicitWidth: trafficBadgeText.implicitWidth + 12
                    implicitHeight: 18
                    Text {
                        id: trafficBadgeText
                        anchors.centerIn: parent
                        text: parent.blk > 0 ? (parent.blk + " 拦截") : "Live"
                        color: parent.blk > 0 ? Theme.red : Theme.green
                        font.pixelSize: 10
                        font.weight: Font.DemiBold
                    }
                }
            }

            MouseArea {
                id: trafficHover
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: studio.setActivePage("traffic")
            }
        }

        // Parallel MVP 1.1 Placeholders (Out of Scope for Issue #62)
        Repeater {
            model: [
                {
                    label: "📊 额度续航与成本",
                    hint: "由并行 MVP 1.1 任务交付：Token 构成拆解、四级分流占比与 429 接管韧性"
                },
                {
                    label: "📜 审计与防泄密战报",
                    hint: "由并行 MVP 1.1 任务交付：HMAC-SHA256 不可篡改审计回放与合规举证导出"
                },
                {
                    label: "🧪 策略演练沙盒",
                    hint: "由并行 MVP 1.1 任务交付：60 秒红蓝对抗自检与 X-Ray 脱敏沙盒"
                }
            ]

            delegate: Rectangle {
                required property var modelData
                Layout.fillWidth: true
                Layout.preferredHeight: 32
                radius: 8
                opacity: 0.54
                color: futureHover.containsMouse ? Theme.bgSurface : "transparent"

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    Text {
                        text: modelData.label
                        color: Theme.textSecondary
                        font.pixelSize: 12
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                    }
                    Rectangle {
                        radius: 9
                        color: Theme.bgSurface2
                        implicitWidth: 28
                        implicitHeight: 17
                        Text {
                            anchors.centerIn: parent
                            text: "v1.1"
                            color: Theme.textMuted
                            font.pixelSize: 10
                        }
                    }
                }

                MouseArea {
                    id: futureHover
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: studio.showToast(modelData.hint)
                }
            }
        }

        Text {
            text: "MVP 1.0 控制面"
            color: Theme.textMuted
            font.pixelSize: 11
            font.weight: Font.DemiBold
            leftPadding: 10
            topPadding: 12
            bottomPadding: 4
        }

        // Nav: Pools & Trust Tiers
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            radius: 8
            color: (studio && studio.activePage === "pools")
                   ? Theme.accentSoft
                   : (poolsHover.containsMouse ? Theme.bgSurface : "transparent")

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                spacing: 6

                Text {
                    text: "🛡️ 账号池与信任分级"
                    color: (studio && studio.activePage === "pools") ? Theme.accentText : Theme.textSecondary
                    font.pixelSize: 12
                    font.weight: (studio && studio.activePage === "pools") ? Font.DemiBold : Font.Medium
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }

                Rectangle {
                    radius: 9
                    color: Theme.bgSurface2
                    implicitWidth: poolsBadgeText.implicitWidth + 12
                    implicitHeight: 18
                    Text {
                        id: poolsBadgeText
                        anchors.centerIn: parent
                        text: studio ? String(studio.upstreamCount) : "0"
                        color: Theme.textMuted
                        font.pixelSize: 10
                    }
                }
            }

            MouseArea {
                id: poolsHover
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: studio.setActivePage("pools")
            }
        }

        // Nav: Agents & Routing
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            radius: 8
            color: (studio && studio.activePage === "agents")
                   ? Theme.accentSoft
                   : (agentsHover.containsMouse ? Theme.bgSurface : "transparent")

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                spacing: 6

                Text {
                    text: "🔌 Agent 接入与路由"
                    color: (studio && studio.activePage === "agents") ? Theme.accentText : Theme.textSecondary
                    font.pixelSize: 12
                    font.weight: (studio && studio.activePage === "agents") ? Font.DemiBold : Font.Medium
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }

                Rectangle {
                    radius: 9
                    color: {
                        if (!studio) return Theme.bgSurface2
                        if (studio.danglingAgentCount > 0) return Theme.redSoft
                        if (studio.driftAgentCount > 0) return Theme.orangeSoft
                        return Theme.bgSurface2
                    }
                    implicitWidth: agentsBadgeText.implicitWidth + 12
                    implicitHeight: 18
                    Text {
                        id: agentsBadgeText
                        anchors.centerIn: parent
                        color: {
                            if (!studio) return Theme.textMuted
                            if (studio.danglingAgentCount > 0) return Theme.red
                            if (studio.driftAgentCount > 0) return Theme.orange
                            return Theme.textMuted
                        }
                        font.pixelSize: 10
                        text: {
                            if (!studio) return "5"
                            if (studio.danglingAgentCount > 0) return studio.danglingAgentCount + " 悬空"
                            if (studio.driftAgentCount > 0) return studio.driftAgentCount + " 漂移"
                            return String(studio.agents.length)
                        }
                    }
                }
            }

            MouseArea {
                id: agentsHover
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: studio.setActivePage("agents")
            }
        }

        Item { Layout.fillHeight: true }

        // Bottom Storage / Backend Info Card
        Rectangle {
            Layout.fillWidth: true
            height: 1
            color: Theme.border
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 6
            radius: 8
            color: Theme.bgSurface
            border.color: Theme.border
            implicitHeight: storageCol.implicitHeight + 16

            ColumnLayout {
                id: storageCol
                anchors.fill: parent
                anchors.margins: 8
                spacing: 3

                Text {
                    text: studio ? studio.storageHeadline : "Local · RocksDB (4 CFs)"
                    color: (studio && studio.enterpriseMode) ? Theme.indigoText : Theme.textPrimary
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                Text {
                    text: studio ? studio.storageEndpoint : "IPC: ~/.lexweir/ctl.sock"
                    color: Theme.textSecondary
                    font.family: Theme.fontMono
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                Text {
                    text: trafficVmRef
                          ? (trafficVmRef.fifoUsageText + " · 0 明文")
                          : (studio ? studio.storageDetail : "Data Plane: RCU 只读快照")
                    color: Theme.textMuted
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }
        }
    }
}
