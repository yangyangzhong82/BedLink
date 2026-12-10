// 此组件嵌入当前客户端的设置页模块，共用原生按钮、输入框和焦点系统。
const bedlinkPage = (() => {
    const { path, labels } = __BEDLINK_OPTIONS__;
    let serial = 0;
    function encodeAction(action) {
        const bytes = new TextEncoder().encode(JSON.stringify(action));
        let binary = "";
        for (const byte of bytes) binary += String.fromCharCode(byte);
        return btoa(binary).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
    }
    function request(action, ticket = "") {
        return new Promise((resolve, reject) => {
            const xhr = new XMLHttpRequest();
            const file = action ? "act-b64-" + encodeAction(action) : "state-" + ticket;
            xhr.open("GET", path + file + "." + Date.now() + "-" + (++serial) + ".json", true);
            xhr.timeout = 5000;
            xhr.onload = () => {
                try {
                    const value = JSON.parse(xhr.responseText);
                    if (value.failure) reject(value.failure);
                    else resolve(value);
                } catch (_) { reject(labels.unavailable); }
            };
            xhr.onerror = xhr.ontimeout = () => reject(labels.unavailable);
            xhr.send();
        });
    }

    function Panel({ close, react, settingsOnly = false }) {
        const t = react;
        const h = t.createElement;
        const [state, setState] = t.useState(null);
        const [settings, setSettings] = t.useState(settingsOnly);
        const [address, setAddress] = t.useState("");
        const [automatic, setAutomatic] = t.useState(false);
        const [notice, setNotice] = t.useState("");
        const [busy, setBusy] = t.useState(false);
        const pending = t.useRef("");
        const mounted = t.useRef(false);
        const settingsInitialized = t.useRef(false);

        t.useEffect(() => {
            mounted.current = true;
            let timer;
            async function update() {
                let status = "offline";
                try {
                    const next = await request(null, pending.current);
                    if (!mounted.current) return;
                    status = next.status;
                    setState(next);
                    if (settingsOnly && !settingsInitialized.current) {
                        settingsInitialized.current = true;
                        setAddress(next.address);
                        setAutomatic(next.autoConnect);
                    }
                    if (pending.current && next.result && next.result.id === pending.current) {
                        pending.current = "";
                        setBusy(false);
                        setNotice(next.result.message);
                        if (next.result.saved && !settingsOnly) setSettings(false);
                    }
                } catch (error) {
                    if (mounted.current) setNotice(String(error));
                }
                if (mounted.current) timer = setTimeout(update, pending.current ? 200 : status === "online" ? 1000 : 2000);
            }
            update();
            return () => { mounted.current = false; clearTimeout(timer); };
        }, []);

        async function act(kind, args) {
            if (pending.current) return;
            const id = String(Date.now()) + "-" + (++serial);
            pending.current = id;
            setBusy(true);
            setNotice("");
            try {
                await request(Object.assign({ kind, id }, args));
            } catch (error) {
                if (!mounted.current) return;
                pending.current = "";
                setBusy(false);
                setNotice(String(error));
            }
        }

        function edit() {
            if (!state) return;
            setAddress(state.address);
            setAutomatic(state.autoConnect);
            setNotice("");
            setSettings(true);
        }
        function button(text, click, disabled, variant = "secondary") {
            return h(Cg, { onClick: click, disabled: !!disabled, variant }, text);
        }
        const gap = () => h(Ud, { size: 2 });
        const line = { display: "flex", flexDirection: "row", alignItems: "center", justifyContent: "space-between" };
        const rooms = state ? state.rooms : [];
        const rows = rooms.map(room => h("div", { key: room.roomId, style: {
            backgroundColor: "#353638", marginBottom: "0.4rem", padding: "0.6rem", ...line
        } }, h("div", null, h("div", null, room.roomName), h("div", { style: { color: "#c6c6c6" } },
            room.hostName + "   " + room.currentPlayers + " / " + room.maxPlayers)),
            state.room === room.roomId
                ? button(labels.leave, () => act("leave"), busy || state.pending)
                : button(labels.join, () => act("join", { room: room.roomId }),
                    busy || state.pending || !!state.room || room.state === "full")));

        return h("div", { style: { display: "flex", flexDirection: "column", width: "100%", height: "100%",
            backgroundColor: "#202122", color: "#ffffff", padding: "1rem", boxSizing: "border-box" } },
            h("div", { style: line }, h("div", { style: { width: "22%" } },
                button(labels.back, settings ? (settingsOnly ? close : () => { setSettings(false); setNotice(""); }) : close, busy)),
                h("div", null, settings ? labels.settings : labels.title),
                h("div", { style: { width: "30%" } }, settings ? null : button(labels.settings, edit, !state || busy))), gap(),
            h("div", null, state ? state.retryMessage || labels[state.status] : labels.loading),
            state && state.error ? h("div", null, state.error) : null, gap(),
            settings ? h("div", null,
                h(Og, { label: labels.address, placeholder: "wss://example.org/ws", value: address,
                    maxLength: 1024, onChange: setAddress }), gap(),
                button(labels.auto + "  " + (automatic ? labels.on : labels.off), () => setAutomatic(!automatic), busy),
                gap(), button(labels.apply, () => act("save", { address, automatic }), busy, "primary"))
            : h("div", { style: { flexGrow: 1, overflowY: "auto" } },
                rooms.length ? rows : h("div", null, state && state.status === "online" ? labels.empty : "")),
            h("div", null, notice));
    }

    function SettingsCreatePanel({ close, react }) {
        const t = react;
        const h = t.createElement;
        const [state, setState] = t.useState(null);
        const [name, setName] = t.useState("");
        const [notice, setNotice] = t.useState("");
        const [busy, setBusy] = t.useState(false);
        const pending = t.useRef("");
        const mounted = t.useRef(false);

        t.useEffect(() => {
            mounted.current = true;
            let timer;
            async function update() {
                let status = "offline";
                try {
                    const next = await request(null, pending.current);
                    if (!mounted.current) return;
                    status = next.status;
                    setState(next);
                    if (pending.current && next.result && next.result.id === pending.current) {
                        pending.current = "";
                        setBusy(false);
                        setNotice(next.result.message);
                    }
                } catch (error) {
                    if (mounted.current) setNotice(String(error));
                }
                if (mounted.current) timer = setTimeout(update, pending.current ? 200 : status === "online" ? 1000 : 2000);
            }
            update();
            return () => { mounted.current = false; clearTimeout(timer); };
        }, []);

        async function act(kind, room = "") {
            if (pending.current) return;
            const id = String(Date.now()) + "-" + (++serial);
            pending.current = id;
            setBusy(true);
            setNotice("");
            try {
                await request({ kind, id, room });
            } catch (error) {
                if (!mounted.current) return;
                pending.current = "";
                setBusy(false);
                setNotice(String(error));
            }
        }

        const activeRoom = !!(state && state.host && state.room);
        const room = activeRoom && state.rooms.find(entry => entry.roomId === state.room);
        const canCreate = !!(state && state.status === "online" && state.hosting && !state.room && !state.pending);
        const status = state && !state.hosting ? labels.need_host
            : state ? state.retryMessage || labels[state.status] : labels.loading;
        const gap = () => h("div", { style: { height: "16px" } });
        const button = (text, onClick, disabled, primary = false) =>
            h(Cg, { onClick, disabled: !!disabled, variant: primary ? "primary" : "secondary" }, text);

        return h("div", { style: { display: "flex", flexDirection: "column", width: "100%", height: "100%",
            backgroundColor: "#202122", color: "#ffffff", padding: "1rem", boxSizing: "border-box", overflowY: "auto" } },
            h("div", { style: { wordBreak: "break-all" } }, activeRoom ? (room ? room.roomName : name.trim() || labels.room_name) : labels.create_room), gap(),
            activeRoom
                ? h("div", null,
                    h("div", null, labels.room_active), gap(),
                    room ? h("div", null,
                        h("div", { style: { wordBreak: "break-all" } }, labels.room_host + "  " + room.hostName),
                        h("div", null, labels.room_players + "  " + room.currentPlayers + " / " + room.maxPlayers))
                        : h("div", null, labels.loading), gap(),
                    h("div", null, labels.room_id),
                    h("div", { style: { wordBreak: "break-all" } }, state.room), gap(),
                    h("div", { style: { width: "12rem", maxWidth: "100%" } },
                        button(labels.close_room, () => act("leave"), busy || state.pending)))
                : h("div", null,
                    h(Og, { label: labels.room_name, value: name, maxLength: 48, onChange: setName }), gap(),
                    h("div", null, status), gap(),
                    button(labels.create, () => act("create", name.trim()), busy || !canCreate || !name.trim(), true)),
            notice ? h("div", null, notice) : null, gap(),
            h("div", { style: { width: "8rem", maxWidth: "100%" } }, button(labels.back, close, busy)));
    }

    return {
        title: labels.title,
        labels,
        Panel,
        SettingsCreatePanel
    };
})();
