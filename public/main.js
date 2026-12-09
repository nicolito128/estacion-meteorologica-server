const REFRESH_MS = 60000;   // los datos llegan cada varios minutos, no hace falta más
const STALE_MS = 30 * 60000; // sin datos hace más de esto => se marca en rojo

const SENSORS = [
    { path: "temperature", title: "Temperatura", unit: "°C" },
    { path: "humidity", title: "Humedad relativa", unit: "%RH" },
    { path: "wind-speed", title: "Velocidad del viento", unit: "km/h" },
    { path: "pressure", title: "Presión atmosférica", unit: "hPa" },
    { path: "sea-level", title: "Nivel del mar", unit: "m" },
    { path: "uv", title: "Índice UV", unit: "" },
];

const esc = (s) => String(s).replace(/[&<>"']/g, (c) => `&#${c.charCodeAt(0)};`);
const fmt = (n) => Number(n).toFixed(2);
const fmtDate = (ts) => new Date(ts).toLocaleString("es-AR", { dateStyle: "short", timeStyle: "medium" });

function ago(ms) {
    const m = Math.round(ms / 60000);
    if (m < 1) return "hace instantes";
    if (m < 60) return `hace ${m} min`;
    return m < 1440 ? `hace ${Math.floor(m / 60)} h` : `hace ${Math.floor(m / 1440)} d`;
}

function buildCard(s) {
    const card = document.createElement("section");
    card.className = "card";
    card.innerHTML = `
        <h2>${s.title}</h2>
        <div class="current"><span data-r="value">--</span> <small>${s.unit}</small></div>
        <div class="updated" data-r="updated">Sin datos</div>
        <div class="stats">
            <div>Promedio<b data-r="avg">--</b></div>
            <div>Mínimo<b data-r="min">--</b></div>
            <div>Máximo<b data-r="max">--</b></div>
        </div>
        <div class="table-container">
            <table>
                <thead><tr><th>Fecha</th><th>Host</th><th>${s.unit || "Valor"}</th></tr></thead>
                <tbody data-r="body"></tbody>
            </table>
        </div>`;
    s.el = Object.fromEntries([...card.querySelectorAll("[data-r]")].map((n) => [n.dataset.r, n]));
    document.getElementById("cards").appendChild(card);
}

async function updateSensor(s) {
    try {
        const res = await fetch(`/measurements/${s.path}`);
        if (!res.ok) throw new Error(res.status);
        const { data, stats } = await res.json();
        if (!data?.length) return;

        // Más nuevo primero; una sola asignación al DOM
        s.el.body.innerHTML = data.slice().reverse()
            .map((m) => `<tr><td>${esc(fmtDate(m.timestamp))}</td><td>${esc(m.host)}</td><td>${fmt(m.value)}</td></tr>`)
            .join("");

        const last = data[data.length - 1];
        const age = Date.now() - new Date(last.timestamp).getTime();
        s.el.value.textContent = fmt(last.value);
        s.el.updated.textContent = `Actualizado ${ago(age)}`;
        s.el.updated.classList.toggle("stale", age > STALE_MS);
        s.el.avg.textContent = fmt(stats.avg);
        s.el.min.textContent = fmt(stats.min);
        s.el.max.textContent = fmt(stats.max);
    } catch (e) {
        console.error(`Error actualizando ${s.path}`, e);
    }
}

const updateAll = () => Promise.all(SENSORS.map(updateSensor));
const updateIfVisible = () => document.hidden || updateAll();

// Uptime: se consulta al servidor una vez por minuto y se incrementa localmente cada segundo
let uptimeMs = 0;
async function syncUptime() {
    try {
        uptimeMs = (await (await fetch("/ping")).json()).ping;
    } catch (e) {
        console.error(e);
    }
}

function renderUptime() {
    const t = Math.floor(uptimeMs / 1000);
    const p = (n) => String(n).padStart(2, "0");
    document.getElementById("ping").textContent = `${p(Math.floor(t / 3600))}:${p(Math.floor(t / 60) % 60)}:${p(t % 60)}`;
    uptimeMs += 1000;
}

SENSORS.forEach(buildCard);
updateAll();
syncUptime().then(renderUptime);
setInterval(updateIfVisible, REFRESH_MS);
document.addEventListener("visibilitychange", updateIfVisible);
setInterval(syncUptime, REFRESH_MS);
setInterval(renderUptime, 1000);
