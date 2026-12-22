import QtQuick
import QtQuick.Layouts
import ScBackend

// Library: likes, playlists & albums, listening history, following.
Item {
    id: root

    property string section: "likes"
    readonly property string me: Api.ready ? "/users/" + Api.me.id : ""
    readonly property var sections: [
        { key: "likes", label: qsTr("Likes"), grid: false, title: qsTr("Liked tracks"), path: () => root.me ? root.me + "/track_likes" : "" },
        { key: "playlists", label: qsTr("Playlists & albums"), grid: true, title: qsTr("Playlists"), path: () => Api.ready ? "/me/library/all" : "" },
        { key: "history", label: qsTr("History"), grid: false, title: qsTr("History"), path: () => Api.ready ? "/me/play-history/tracks" : "" },
        { key: "following", label: qsTr("Following"), grid: true, title: qsTr("Following"), path: () => root.me ? root.me + "/followings" : "" }
    ]

    // Lists made elsewhere (likes from the phone, history from the site) change behind our back: a section
    // shown again after a while reloads, and the refresh button reloads it right away.
    readonly property int staleAfterMs: 2 * 60 * 1000
    readonly property int historyStaleMs: 15 * 1000

    function refresh(list, force, maxAge) {
        if (!list || !list.listModel)
            return
        const age = maxAge !== undefined ? maxAge
                                         : (list.sectionKey === "history" ? historyStaleMs : staleAfterMs)
        if (!(force || list.listModel.isStale(age)))
            return
        list.listModel.refresh()
        if (list.sectionKey === "likes")
            Api.refreshLikedIds()
    }
    function currentList() {
        const loader = sectionRepeater.itemAt(root.sections.findIndex(s => s.key === root.section))
        return loader ? loader.item : null
    }
    function historyList() {
        const loader = sectionRepeater.itemAt(root.sections.findIndex(s => s.key === "history"))
        return loader ? loader.item : null
    }
    // Another device (or the website) played something: refresh Listening history even when another tab is up.
    // A list scrolled away from the top is left alone so a background sync never yanks it back to the start.
    function syncHistory(force) {
        const list = historyList()
        if (!list || !list.listModel)
            return
        if (list.visible && list.contentY > 1)
            return
        if (force || list.listModel.isStale(historyStaleMs))
            refresh(list, true)
    }
    function notePlayed(track) {
        if (!track || track.kind !== "track")
            return
        const list = historyList()
        if (list && list.listModel)
            list.listModel.prependPlay(track)
    }
    onVisibleChanged: if (visible) refresh(currentList(), false)
    Connections {
        target: Api
        function onPlayReported(track) { root.notePlayed(track) }
    }
    Connections {
        target: App
        function onWindowActivated() { root.syncHistory(true) }
    }
    Timer {
        interval: 30 * 1000
        repeat: true
        running: root.visible && Api.ready && App.windowActive
        onTriggered: root.syncHistory(false)
    }

    PageHeader {
        id: header
        page: root
        width: parent.width
        title: qsTr("Library")
        IconButton { icon: "refresh"; tip: "Refresh"; onClicked: root.refresh(root.currentList(), true) }
    }

    ChipBar {
        id: chips
        anchors.top: header.bottom
        x: Style.gutter
        width: parent.width - 2 * Style.gutter
        chips: root.sections
        current: root.section
        onPicked: (key) => root.section = key
    }

    StackLayout {
        anchors.top: chips.bottom
        anchors.topMargin: 12
        anchors.bottom: parent.bottom
        width: parent.width
        currentIndex: root.sections.findIndex(s => s.key === root.section)

        Repeater {
            id: sectionRepeater
            model: root.sections
            Loader {
                id: sectionLoader
                required property var modelData
                // created when first shown, then kept
                active: false
                Component.onCompleted: if (StackLayout.isCurrentItem) active = true
                StackLayout.onIsCurrentItemChanged: {
                    if (!StackLayout.isCurrentItem)
                        return
                    if (active)
                        root.refresh(item, item.sectionKey === "history")
                    else
                        active = true
                }
                sourceComponent: sectionLoader.modelData.grid ? gridComp : listComp

                Component {
                    id: listComp
                    ItemList {
                        id: list
                        readonly property string sectionKey: sectionLoader.modelData.key
                        contextTitle: sectionLoader.modelData.title
                        listModel: PagedListModel { path: sectionLoader.modelData.path(); pageSize: 50; cached: true }
                        // likes and unlikes made here show up at once
                        Connections {
                            target: Api
                            enabled: list.sectionKey === "likes"
                            function onLikeChanged(track, liked) {
                                if (!liked)
                                    list.listModel.removeById(track.id)
                                else if (track.title)
                                    list.listModel.prepend(track)
                                else
                                    list.listModel.refresh()
                            }
                        }
                    }
                }
                Component {
                    id: gridComp
                    ItemGrid {
                        readonly property string sectionKey: sectionLoader.modelData.key
                        contextTitle: sectionLoader.modelData.title
                        listModel: PagedListModel { path: sectionLoader.modelData.path(); pageSize: 50; cached: true }
                    }
                }
            }
        }
    }
}
