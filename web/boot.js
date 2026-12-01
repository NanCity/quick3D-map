"use strict";

(() => {
    const loading = document.getElementById("loading");
    const status = document.getElementById("status");
    const detail = document.getElementById("detail");
    const retry = document.getElementById("retry");
    let failed = false;
    let loaded = false;

    function fail(message)
    {
        if (failed)
        {
            return;
        }
        failed = true;
        loading.hidden = false;
        status.textContent = "地图暂时无法打开";
        detail.textContent = message;
        document.getElementById("spinner").hidden = true;
        retry.hidden = false;
    }

    retry.addEventListener("click", () => location.reload());
    window.addEventListener("error", (event) => fail(event.message || "加载文件失败，请刷新页面重试。"));
    window.addEventListener("unhandledrejection", (event) => fail(String(event.reason)));

    async function isolate()
    {
        if (self.crossOriginIsolated)
        {
            return true;
        }
        if (!window.isSecureContext || !("serviceWorker" in navigator))
        {
            throw new Error("请通过 HTTPS 使用支持 WebAssembly 的新版 Chrome、Edge 或 Firefox 打开。");
        }
        status.textContent = "正在准备浏览器运行环境…";
        await navigator.serviceWorker.register("coi-serviceworker.js", { scope: "./", updateViaCache: "none" });
        await navigator.serviceWorker.ready;
        // Pages 不能设置自定义响应头，由同源 Service Worker 接管后重载一次导航。
        if (!navigator.serviceWorker.controller)
        {
            await new Promise((resolve, reject) => {
                const timer = setTimeout(() => reject(new Error("浏览器未允许地图运行环境启动，请允许此站点的 Service Worker 后重试。")), 15000);
                navigator.serviceWorker.addEventListener("controllerchange", () => {
                    clearTimeout(timer);
                    resolve();
                }, { once: true });
                if (navigator.serviceWorker.controller)
                {
                    clearTimeout(timer);
                    resolve();
                }
            });
        }
        if (sessionStorage.getItem("aksu-isolation-reload") === "1")
        {
            throw new Error("浏览器未启用地图需要的跨源隔离，请使用独立标签页打开并允许站点存储。");
        }
        sessionStorage.setItem("aksu-isolation-reload", "1");
        location.reload();
        return false;
    }

    async function start()
    {
        if (!await isolate())
        {
            return;
        }
        sessionStorage.removeItem("aksu-isolation-reload");
        const context = document.createElement("canvas").getContext("webgl2");
        if (!context)
        {
            throw new Error("此浏览器或显卡未启用 WebGL 2，请开启硬件加速后重试。");
        }
        context.getExtension("WEBGL_lose_context")?.loseContext();
        if (typeof qtLoad !== "function" || typeof aksu_entry !== "function")
        {
            throw new Error("三维程序文件未下载完成，请检查网络并刷新页面。");
        }
        status.textContent = "正在下载三维程序和阿克苏数据…";
        await qtLoad({
            print: (message) => console.info(message),
            printErr: (message) => console.error(message),
            onAbort: (message) => fail("三维程序启动中断：" + message),
            setStatus: (message) => {
                if (!loaded && message)
                {
                    status.textContent = "正在加载阿克苏地图…";
                }
            },
            qt: {
                entryFunction: aksu_entry,
                containerElements: [document.getElementById("canvas")],
                onLoaded: () => {
                    if (!failed)
                    {
                        loaded = true;
                        loading.hidden = true;
                        document.getElementById("canvas").focus();
                    }
                },
                onExit: (exit) => fail("三维程序已退出。" + (exit?.text || "请重新加载。"))
            }
        });
    }

    start().catch((error) => {
        console.error(error);
        fail(error.message || String(error));
    });
})();
