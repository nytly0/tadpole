const status = document.getElementById("status");
const autoToggle = document.getElementById("auto-toggle");
const stopButton = document.getElementById("stop-button");
const energySlider = document.getElementById("energy");
const energyValue = document.getElementById("energy-value");
const dutySlider = document.getElementById("duty");
const dutyValue = document.getElementById("duty-value");

const directionRoutes = {
    forward: "/forward",
    backward: "/backward",
    left: "/left",
    right: "/right",
};
const directionLabels = {
    forward: "Forward",
    backward: "Back",
    left: "Left",
    right: "Right",
};
const joystickThreshold = 25;
const activeDirections = new Set();
let autoEnabled = false;
let autoRequestInProgress = false;
let joystickDeflected = false;
let joystickLockedUntilCenter = false;

function updateStatus() {
    const activeLabels = [...activeDirections].map(
        (direction) => directionLabels[direction],
    );
    status.textContent = activeLabels.length
        ? `${activeLabels.join(" + ")} active`
        : autoEnabled
          ? "Auto mode active"
          : "Ready";
}

function sendDirectionCommand(direction, isPressed) {
    fetch(directionRoutes[direction], {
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
            if (isPressed) {
                applyDirections(new Set());
            }
            status.textContent = "Connection error";
        });
}

// Send only directions whose state changed; the ESP32 still enforces interlocks.
function applyDirections(nextDirections) {
    for (const direction of activeDirections) {
        if (!nextDirections.has(direction)) {
            activeDirections.delete(direction);
            sendDirectionCommand(direction, false);
        }
    }

    for (const direction of nextDirections) {
        if (!activeDirections.has(direction)) {
            activeDirections.add(direction);
            sendDirectionCommand(direction, true);
        }
    }

    updateStatus();
}

// Convert the library's signed axes into one vertical and one horizontal command.
function handleJoystickMove(stick) {
    const x = Number(stick.x);
    const y = Number(stick.y);
    const requestedDirections = new Set();

    if (y > joystickThreshold) {
        requestedDirections.add("forward");
    } else if (y < -joystickThreshold) {
        requestedDirections.add("backward");
    }

    if (x > joystickThreshold) {
        requestedDirections.add("right");
    } else if (x < -joystickThreshold) {
        requestedDirections.add("left");
    }

    joystickDeflected =
        Math.abs(x) > joystickThreshold || Math.abs(y) > joystickThreshold;

    if (joystickLockedUntilCenter) {
        applyDirections(new Set());
        if (!joystickDeflected) {
            joystickLockedUntilCenter = false;
        }
        return;
    }

    if (autoEnabled && requestedDirections.size > 0) {
        joystickLockedUntilCenter = joystickDeflected;
        applyDirections(new Set());
        setAuto(false);
        return;
    }

    applyDirections(requestedDirections);
}

// Auto starts from a clean stop; joystick input works with both mouse and touch.
if (typeof JoyStick === "undefined") {
    status.textContent = "Joystick library failed to load";
} else {
    new JoyStick("joyDiv", {
        title: "joystick",
        internalFillColor: "#b7d5a5",
        internalStrokeColor: "#526648",
        externalStrokeColor: "#758270",
        internalDrawArrows: true,
        autoReturnToCenter: true,
    }, handleJoystickMove);

    // Keep mouse control working in desktop browsers that also expose touch events.
    const joystickCanvas = document.getElementById("joystick");
    let mousePointerId = null;

    function handleMousePointer(event) {
        const bounds = joystickCanvas.getBoundingClientRect();
        const range = bounds.width / 4;
        const x = Math.max(-100, Math.min(100,
            ((event.clientX - bounds.left - bounds.width / 2) / range) * 100,
        ));
        const y = Math.max(-100, Math.min(100,
            ((bounds.top + bounds.height / 2 - event.clientY) / range) * 100,
        ));

        handleJoystickMove({ x, y });
    }

    joystickCanvas.addEventListener("pointerdown", (event) => {
        if (event.pointerType !== "mouse") {
            return;
        }

        event.preventDefault();
        mousePointerId = event.pointerId;
        joystickCanvas.setPointerCapture(mousePointerId);
        handleMousePointer(event);
    });

    joystickCanvas.addEventListener("pointermove", (event) => {
        if (event.pointerId === mousePointerId) {
            handleMousePointer(event);
        }
    });

    function releaseMousePointer(event) {
        if (event.pointerId !== mousePointerId) {
            return;
        }

        mousePointerId = null;
        handleJoystickMove({ x: 0, y: 0 });
    }

    joystickCanvas.addEventListener("pointerup", releaseMousePointer);
    joystickCanvas.addEventListener("pointercancel", releaseMousePointer);
}

function updateAutoUi(enabled) {
    autoEnabled = enabled;
    autoToggle.textContent = `Auto: ${enabled ? "On" : "Off"}`;
    autoToggle.classList.toggle("on", enabled);
    autoToggle.setAttribute("aria-pressed", String(enabled));
    updateStatus();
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

// Read the firmware's value so a reloaded page shows the current setting.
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
        joystickLockedUntilCenter = joystickDeflected;
        applyDirections(new Set());
    }
    setAuto(enabling);
});

// Stop also blocks a still-deflected joystick until it returns to center.
stopButton.addEventListener("click", async () => {
    joystickLockedUntilCenter = joystickDeflected;
    applyDirections(new Set());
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

window.setInterval(syncAutoUi, 1000);
syncAutoUi();
syncEnergyUi();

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

window.addEventListener("blur", () => {
    joystickLockedUntilCenter = joystickDeflected;
    applyDirections(new Set());
});
window.addEventListener("pagehide", () => applyDirections(new Set()));

// Refresh the existing 500 ms firmware failsafe while the joystick is deflected.
window.setInterval(() => {
    if (activeDirections.size === 0) {
        return;
    }

    fetch("/heartbeat", { method: "POST", keepalive: true }).catch(() => {
        applyDirections(new Set());
        status.textContent = "Connection error";
    });
}, 150);
