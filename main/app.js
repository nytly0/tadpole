const buttons = [...document.querySelectorAll("button[data-url]")];
const status = document.getElementById("status");
const activeButtons = new Set();
const dutySlider = document.getElementById("duty");
const dutyValue = document.getElementById("duty-value");
const autoToggle = document.getElementById("auto-toggle");
const stopButton = document.getElementById("stop-button");
const energySlider = document.getElementById("energy");
const energyValue = document.getElementById("energy-value");
let autoEnabled = false;
let autoRequestInProgress = false;

function updateStatus() {
    const activeLabels = [...activeButtons].map((button) =>
        button.dataset.label
    );
    status.textContent = activeLabels.length
        ? `${activeLabels.join(" + ")} active`
        : "Ready";
}

function sendCommand(button, isPressed) {
    fetch(button.dataset.url, {
        method: "POST",
        headers: { "Content-Type": "text/plain" },
        body: isPressed ? "1" : "0",
        keepalive: !isPressed,
    })
        .then((response) => {
            if (!response.ok) {
                throw new Error(`HTTP ${response.status}`);
            }
        })
        .catch(() => {
            if (activeButtons.delete(button)) {
                button.classList.remove("on");
                updateStatus();
            }
            status.textContent = "Connection error";
        });
}

// Release the opposite direction locally as well as relying on firmware interlocks.
function releaseOpposite(button) {
    const opposite = buttons.find(
        (candidate) => candidate.dataset.url === button.dataset.opposite,
    );
    if (opposite) {
        release(opposite);
    }
}

function press(button, event) {
    event.preventDefault();
    if (autoEnabled) {
        setAuto(false);
        return;
    }
    if (activeButtons.has(button)) {
        return;
    }

    releaseOpposite(button);
    activeButtons.add(button);
    button.classList.add("on");
    updateStatus();
    button.setPointerCapture(event.pointerId);
    sendCommand(button, true);
}

function release(button) {
    if (!activeButtons.delete(button)) {
        return;
    }

    button.classList.remove("on");
    updateStatus();
    sendCommand(button, false);
}

function releaseAll() {
    [...activeButtons].forEach(release);
}

// Keep the toggle synchronized when auto mode ends on the ESP32.
function updateAutoUi(enabled) {
    autoEnabled = enabled;
    autoToggle.textContent = `Auto: ${enabled ? "On" : "Off"}`;
    autoToggle.classList.toggle("on", enabled);
    autoToggle.setAttribute("aria-pressed", String(enabled));
}

async function syncAutoUi() {
    if (autoRequestInProgress) {
        return;
    }
    try {
        const response = await fetch("/auto");
        if (!response.ok) {
            throw new Error(`HTTP ${response.status}`);
        }
        updateAutoUi((await response.text()) === "1");
    } catch {
        status.textContent = "Connection error";
    }
}

// Read the firmware's value so a reloaded page keeps the slider accurate.
async function syncEnergyUi() {
    try {
        const response = await fetch("/energy");
        if (!response.ok) {
            throw new Error(`HTTP ${response.status}`);
        }
        const energy = Number(await response.text());
        if (!Number.isInteger(energy) || energy < 0 || energy > 100) {
            throw new Error("Invalid energy response");
        }
        energySlider.value = String(energy);
        energyValue.value = `${energy}%`;
    } catch {
        status.textContent = "Connection error";
    }
}

// The firmware starts/stops the state machine and always clears motion on a toggle.
async function setAuto(enabled) {
    autoRequestInProgress = true;
    autoToggle.disabled = true;
    try {
        const response = await fetch("/auto", {
            method: "POST",
            headers: { "Content-Type": "text/plain" },
            body: enabled ? "1" : "0",
        });
        if (!response.ok) {
            throw new Error(`HTTP ${response.status}`);
        }
        updateAutoUi(enabled);
        status.textContent = enabled ? "Auto mode active" : "Stopped";
    } catch {
        status.textContent = "Connection error";
    } finally {
        autoRequestInProgress = false;
        autoToggle.disabled = false;
    }
}

autoToggle.addEventListener("click", () => {
    const enabling = !autoEnabled;
    if (enabling) {
        releaseAll();
    }
    setAuto(enabling);
});

// A single stop request clears manual outputs and auto mode on the ESP32.
stopButton.addEventListener("click", async () => {
    releaseAll();
    autoRequestInProgress = true;
    autoToggle.disabled = true;
    try {
        const response = await fetch("/stop", { method: "POST" });
        if (!response.ok) {
            throw new Error(`HTTP ${response.status}`);
        }
        updateAutoUi(false);
        status.textContent = "Stopped";
    } catch {
        status.textContent = "Stop failed - check the ESP32 connection";
    } finally {
        autoRequestInProgress = false;
        autoToggle.disabled = false;
    }
});

// A manual press while auto is active cancels auto instead of starting motion.
window.setInterval(syncAutoUi, 1000);
syncAutoUi();
syncEnergyUi();

// Show energy immediately and let the ESP32 apply it to the next freeze.
energySlider.addEventListener("input", () => {
    energyValue.value = `${energySlider.value}%`;
});
energySlider.addEventListener("change", () => {
    fetch("/energy", {
        method: "POST",
        headers: { "Content-Type": "text/plain" },
        body: energySlider.value,
    })
        .then((response) => {
            if (!response.ok) {
                throw new Error(`HTTP ${response.status}`);
            }
        })
        .catch(() => {
            status.textContent = "Connection error";
        });
});

// Send the selected forward/back duty to the ESP32.
dutySlider.addEventListener("input", () => {
    dutyValue.value = `${dutySlider.value}%`;
});
dutySlider.addEventListener("change", () => {
    fetch("/duty", {
        method: "POST",
        headers: { "Content-Type": "text/plain" },
        body: dutySlider.value,
    })
        .then((response) => {
            if (!response.ok) {
                throw new Error(`HTTP ${response.status}`);
            }
        })
        .catch(() => {
            status.textContent = "Connection error";
        });
});

buttons.forEach((button) => {
    button.addEventListener("pointerdown", (event) => press(button, event));
    button.addEventListener("pointerup", () => release(button));
    button.addEventListener("pointercancel", () => release(button));
    button.addEventListener("lostpointercapture", () => release(button));
});

window.addEventListener("blur", releaseAll);
window.addEventListener("pagehide", releaseAll);

// Keep held outputs alive; the ESP32 fails safe if these stop arriving.
window.setInterval(() => {
    if (activeButtons.size === 0) {
        return;
    }
    fetch("/heartbeat", { method: "POST", keepalive: true })
        .catch(() => {
            status.textContent = "Connection error";
            releaseAll();
        });
}, 150);
