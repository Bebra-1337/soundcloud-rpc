import QtQuick
import QtQuick.Controls.Basic
import ScBackend

// Home: recently played plus SoundCloud's own selections (the shelves of soundcloud.com/discover).
Item {
    id: root

    property var shelves: []
    property bool loading: false
    property string error: ""
    property double lastLoadedAt: 0
    property int shelvesRevision: 0
    readonly property int staleAfterMs: 15 * 1000

    function reload() {
        if (!Api.ready || loading)
            return
        loading = true
        const revision = ++root.shelvesRevision
        Api.loadHome((result, err) => {
            if (revision !== root.shelvesRevision)
                return
            root.loading = false
            root.setShelves(result || [])
            root.error = err || ""
            if (!err)
                root.lastLoadedAt = Date.now()
        })
    }

    function setShelves(next) {
        const y = list ? list.contentY : 0
        root.shelves = next
        if (y > 0)
            Qt.callLater(function() {
                const maxY = Math.max(0, list.contentHeight - list.height)
                list.contentY = Math.min(y, maxY)
            })
    }

    // Local plays update Home at once; the server's own Recently Played shelf in mixed-selections repeats
    // tracks, so it gets the same new row while our deduplicated shelf moves the track to the front.
    function notePlayed(track) {
        if (!track || track.kind !== "track" || track.id === undefined || track.id === null)
            return
        let next = root.shelves.slice()
        const title = qsTr("Recently played")
        const lower = title.toLowerCase()
        const id = "" + track.id
        let ownFound = false
        for (let i = 0; i < next.length; ++i) {
            const shelf = next[i]
            if (!shelf || !shelf.items || shelf.items.length === undefined)
                continue
            const own = shelf.id === "recent" || (!ownFound && !shelf.id && (shelf.title || "").toLowerCase() === lower)
            if (own) {
                ownFound = true
                const items = shelf.items.filter(item => ("" + item.id) !== id)
                next[i] = Object.assign({}, shelf, {
                    id: "recent",
                    title: shelf.title || title,
                    items: [track].concat(items).slice(0, 24)
                })
            } else if ((shelf.title || "").toLowerCase() === lower) {
                const items = [track].concat(shelf.items)
                next[i] = Object.assign({}, shelf, { items: items.slice(0, Math.max(20, shelf.items.length)) })
            }
        }
        if (!ownFound)
            next.unshift({ id: "recent", title: title, items: [track] })
        // an in-flight Home reload may have started before the play was reported; its answer would put
        // the old Recently played order back
        ++root.shelvesRevision
        root.loading = false
        root.setShelves(next)
    }

    function greeting() {
        const h = new Date().getHours()
        const part = h < 5 ? qsTr("Good night") : h < 12 ? qsTr("Good morning") : h < 18 ? qsTr("Good afternoon") : qsTr("Good evening")
        //: the greeting above Home: %1 is "Good evening" etc., %2 the user's name
        return Api.me.username ? qsTr("%1, %2").arg(part).arg(Api.me.username) : part
    }

    Component.onCompleted: reload()
    onVisibleChanged: if (visible && Api.ready && !loading
                           && (lastLoadedAt === 0 || Date.now() - lastLoadedAt > staleAfterMs))
        reload()
    Connections {
        target: Api
        function onReadyChanged() { if (Api.ready && root.shelves.length === 0) root.reload() }
        function onPlayReported(track) { root.notePlayed(track) }
    }
    Connections {
        target: App
        function onWindowActivated() {
            if (root.visible && Api.ready && !root.loading)
                root.reload()
        }
    }
    Timer {
        interval: 60 * 1000
        repeat: true
        running: root.visible && Api.ready && App.windowActive
        onTriggered: root.reload()
    }

    PageHeader {
        id: header
        page: root
        width: parent.width
        title: root.greeting()
        IconButton { icon: "refresh"; tip: "Refresh"; onClicked: root.reload() }
    }

    ListView {
        id: list
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        width: parent.width
        clip: true
        spacing: 22
        boundsBehavior: Flickable.StopAtBounds
        model: root.shelves
        bottomMargin: 20
        ScrollBar.vertical: ScrollBar { }
        delegate: Shelf {
            required property var modelData
            width: ListView.view.width
            title: modelData.title
            items: modelData.items
        }
    }

    Spinner {
        anchors.centerIn: parent
        visible: root.loading && root.shelves.length === 0
        color: Style.inkDim
    }
    Text {
        anchors.centerIn: parent
        visible: !root.loading && root.shelves.length === 0 && Api.ready
        text: root.error ? qsTr("Couldn't load Home (%1)").arg(root.error) : qsTr("Nothing to show yet")
        color: Style.inkFaint
        font.pixelSize: 14
    }
}
