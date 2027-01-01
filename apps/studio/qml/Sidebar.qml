import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: sidebar
    color: Theme.bgSidebar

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
            text: "MVP 1.0 控制面"
            color: Theme.textMuted
            font.pixelSize: 11
            font.weight: Font.DemiBold
            leftPadding: 10
            topPadding: 6
            bottomPadding: 4
        }

        // Nav 1: Pools & Trust Tiers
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

        // Nav 2: Agents & Routing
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

        // MVP 1.1 Active & Reserved Observability Entries
        Text {
            text: "MVP 1.1 观测与安全闭环"
            color: Theme.textMuted
            font.pixelSize: 11
            font.weight: Font.DemiBold
            leftPadding: 10
            topPadding: 14
            bottomPadding: 4
        }

        // Nav 3: Policy Drill Sandbox, Red/Blue Self-Test & Team Pack (Active)
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            radius: 8
            color: (studio && studio.activePage === "sandbox")
                   ? Theme.accentSoft
                   : (sandboxHover.containsMouse ? Theme.bgSurface : "transparent")

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                spacing: 6

                Text {
                    text: "🧪 演练与红蓝自检"
                    color: (studio && studio.activePage === "sandbox") ? Theme.accentText : Theme.textSecondary
                    font.pixelSize: 12
                    font.weight: (studio && studio.activePage === "sandbox") ? Font.DemiBold : Font.Medium
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }

                Rectangle {
                    radius: 9
                    color: (studio && studio.selfTestAllPassed)
                           ? Theme.greenSoft
                           : ((studio && studio.selfTestHasWarning) ? Theme.amberSoft : Theme.bgSurface2)
                    implicitWidth: sandboxBadgeText.implicitWidth + 12
                    implicitHeight: 18
                    Text {
                        id: sandboxBadgeText
                        anchors.centerIn: parent
                        text: (studio && studio.selfTestAllPassed)
                              ? "3/3"
                              : ((studio && studio.selfTestHasWarning) ? "WARN" : "v1.1")
                        color: (studio && studio.selfTestAllPassed)
                               ? Theme.green
                               : ((studio && studio.selfTestHasWarning) ? Theme.amber : Theme.textMuted)
                        font.pixelSize: 10
                    }
                }
            }

            MouseArea {
                id: sandboxHover
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: studio.setActivePage("sandbox")
            }
        }

        Repeater {
            model: [
                {
                    label: "📡 实时安检流量",
                    hint: "MVP 1.1 规划：实时安检流量瀑布流（读取 RocksDB cf_traffic_redacted）"
                },
                {
                    label: "📜 审计回放",
                    hint: "MVP 1.1 规划：不可篡改审计回放（读取 RocksDB cf_audit_meta）"
                }
            ]

            delegate: Rectangle {
                required property var modelData
                Layout.fillWidth: true
                Layout.preferredHeight: 32
                radius: 8
                opacity: 0.56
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

        Item { Layout.fillHeight: true }

        // Quick 60s Red/Blue Self-Test Shortcut
        Button {
            Layout.fillWidth: true
            Layout.bottomMargin: 4
            text: "🛡️ 60 秒红蓝安全体检"
            onClicked: studio.openQuickSelfTest()
            contentItem: Text {
                text: parent.text
                color: Theme.green
                font.pixelSize: 12
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 7
                implicitHeight: 32
                color: parent.hovered ? "#3034d399" : Theme.greenSoft
                border.color: Theme.greenBorder
            }
        }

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
                    text: studio ? studio.storageDetail : "Data Plane: RCU 只读快照"
                    color: Theme.textMuted
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }
        }
    }
}
