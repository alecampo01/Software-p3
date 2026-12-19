let port;
let reader;
let writer;
let outputStream;
let inputStream;
let readableStreamClosed;
let writableStreamClosed;
let readLoopPromise;
let keepReading = true;
let isConnected = false;
let isSlaveConnected = null; // null = unknown/checking, true = connected, false = disconnected
let hasPaper = false;
let isDisconnecting = false;

// Job state
let gcodeLines = [];
let currentLineIdx = 0;
let isJobRunning = false;
let isWaitingForOk = false;

// DOM Elements
const btnConnect = document.getElementById('btnConnect');
const statusIndicator = document.getElementById('statusIndicator');
const statusText = document.getElementById('statusText');
const slaveStatusIndicator = document.getElementById('slaveStatusIndicator');
const slaveStatusText = document.getElementById('slaveStatusText');
const paperStatusIndicator = document.getElementById('paperStatusIndicator');
const paperStatusText = document.getElementById('paperStatusText');
const btnStartJob = document.getElementById('btnStartJob');
const gcodePreview = document.getElementById('gcodePreview');

// Translator DOM Elements
const btnTranslate = document.getElementById('btnTranslate');
const textInput = document.getElementById('textInput');
const fileInput = document.getElementById('fileInput');
const brailleOutput = document.getElementById('brailleOutput');
const jobProgress = document.getElementById('jobProgress');
const jobStatus = document.getElementById('jobStatus');
const terminalOutput = document.getElementById('terminalOutput');
const cmdInput = document.getElementById('cmdInput');
const btnSendCmd = document.getElementById('btnSendCmd');
const btnTestSolenoid = document.getElementById('btnTestSolenoid');
const angleSelect = document.getElementById('angleSelect');
const angleJogBtns = document.querySelectorAll('.angle-jog-btn');
const standardJogBtns = document.querySelectorAll('.jog-btn:not(.angle-jog-btn)');

// --- Serial Connection ---

btnConnect.addEventListener('click', async () => {
    btnConnect.disabled = true;
    try {
        if (isConnected) {
            await disconnect();
        } else {
            await connect();
        }
    } finally {
        btnConnect.disabled = false;
    }
});

function handlePortDisconnect() {
    if (isConnected && !isDisconnecting) {
        logToTerminal("Device disconnected", "warning");
        disconnect();
    }
}

async function connect() {
    try {
        if (!navigator.serial) {
            logToTerminal("Error: Web Serial API not supported in this browser. Use Chrome/Edge.", "error");
            return;
        }

        port = await navigator.serial.requestPort();
        await port.open({ baudRate: 115200 }); // Common baud rate for ESP32/GRBL
        port.addEventListener('disconnect', handlePortDisconnect);

        // Setup stream decoding/encoding
        const textDecoder = new TextDecoderStream();
        readableStreamClosed = port.readable.pipeTo(textDecoder.writable);
        inputStream = textDecoder.readable;
        reader = inputStream.getReader();

        const textEncoder = new TextEncoderStream();
        writableStreamClosed = textEncoder.readable.pipeTo(port.writable);
        outputStream = textEncoder.writable;
        writer = outputStream.getWriter();

        isConnected = true;
        updateConnectionUI(true);
        isSlaveConnected = null;
        updateSlaveConnectionUI('checking');
        hasPaper = false;
        updatePaperUI(false);
        logToTerminal("Connected to Master ESP32", "success");

        keepReading = true;
        readLoopPromise = readLoop();
    } catch (e) {
        logToTerminal(`Connection Error: ${e.message}`, "error");
        if (port) {
            await disconnect();
        }
    }
}

async function disconnect() {
    if (isDisconnecting) return;
    isDisconnecting = true;
    keepReading = false;

    if (isJobRunning) {
        stopJob();
    }

    try {
        if (port) {
            port.removeEventListener('disconnect', handlePortDisconnect);
        }

        if (reader) {
            try {
                await reader.cancel();
            } catch (e) {
                // Ignore cancel errors if stream already closed
            }
        }
        if (readLoopPromise) {
            await readLoopPromise.catch(() => { });
            readLoopPromise = null;
        }
        if (readableStreamClosed) {
            await readableStreamClosed.catch(() => { });
            readableStreamClosed = null;
        }

        if (writer) {
            try {
                await writer.close();
            } catch (e) {
                try {
                    await writer.abort();
                } catch (_) { }
            }
            try {
                writer.releaseLock();
            } catch (e) { }
            writer = null;
        }
        if (writableStreamClosed) {
            await writableStreamClosed.catch(() => { });
            writableStreamClosed = null;
        }

        if (port) {
            try {
                await port.close();
            } catch (e) {
                logToTerminal(`Port close warning: ${e.message}`, "warning");
            }
            port = null;
        }
    } finally {
        inputStream = null;
        outputStream = null;
        isConnected = false;
        isSlaveConnected = null;
        hasPaper = false;
        isDisconnecting = false;
        updateConnectionUI(false);
        updateSlaveConnectionUI('disconnected');
        updatePaperUI(false);
        logToTerminal("Disconnected", "warning");
    }
}

function updateConnectionUI(connected) {
    if (connected) {
        statusIndicator.className = 'indicator connected';
        statusText.textContent = 'Connected';
        btnConnect.textContent = 'Disconnect';
        btnConnect.classList.remove('btn-primary');
        btnConnect.classList.add('btn-secondary');
    } else {
        statusIndicator.className = 'indicator disconnected';
        statusText.textContent = 'Disconnected';
        btnConnect.textContent = 'Connect to Machine';
        btnConnect.classList.add('btn-primary');
        btnConnect.classList.remove('btn-secondary');
    }
}

function updateSlaveConnectionUI(state) {
    if (state === 'connected') {
        slaveStatusIndicator.className = 'indicator connected';
        slaveStatusText.textContent = 'Connected';
    } else if (state === 'checking') {
        slaveStatusIndicator.className = 'indicator checking';
        slaveStatusText.textContent = 'Checking...';
    } else {
        slaveStatusIndicator.className = 'indicator disconnected';
        slaveStatusText.textContent = 'Disconnected';
    }
}

function handleSlaveStatusUpdate(connected) {
    if (isSlaveConnected !== connected) {
        isSlaveConnected = connected;
        updateSlaveConnectionUI(connected ? 'connected' : 'disconnected');
        logToTerminal(
            connected ? "Slave ESP32: Connected" : "Slave ESP32: Disconnected",
            connected ? "success" : "warning"
        );
    }
}

function updatePaperUI(present) {
    if (present) {
        paperStatusIndicator.className = 'indicator connected';
        paperStatusText.textContent = 'Paper Detected';
    } else {
        paperStatusIndicator.className = 'indicator disconnected';
        paperStatusText.textContent = 'No Paper';
    }
}

function handlePaperStatusUpdate(present) {
    if (hasPaper !== present) {
        hasPaper = present;
        updatePaperUI(present);
        logToTerminal(
            present ? "Paper Sensor: Paper Detected" : "Paper Sensor: No Paper",
            present ? "success" : "warning"
        );
    }
}

// --- Serial Read/Write ---

async function readLoop() {
    let buffer = "";
    try {
        while (port && port.readable && keepReading) {
            const { value, done } = await reader.read();
            if (done) break;
            if (value) {
                buffer += value;
                const lines = buffer.split('\n');
                buffer = lines.pop(); // keep incomplete line

                for (const line of lines) {
                    const cl = line.trim();
                    if (!cl) continue;

                    if (cl === '[SLAVE:CONNECTED]') {
                        handleSlaveStatusUpdate(true);
                        continue;
                    }
                    if (cl === '[SLAVE:DISCONNECTED]') {
                        handleSlaveStatusUpdate(false);
                        continue;
                    }
                    if (cl === '[PAPER:YES]') {
                        handlePaperStatusUpdate(true);
                        continue;
                    }
                    if (cl === '[PAPER:NO]') {
                        handlePaperStatusUpdate(false);
                        continue;
                    }
                    if (cl === '[HOME:DONE]') {
                        logToTerminal("Homing complete (IO16)", "success");
                        continue;
                    }

                    logToTerminal(`RX: ${cl}`);
                    handleIncomingMessage(cl);
                }
            }
        }
    } catch (error) {
        if (keepReading) {
            logToTerminal(`Read error: ${error.message}`, "error");
        }
    } finally {
        if (reader) {
            try {
                reader.releaseLock();
            } catch (e) { }
            reader = null;
        }
    }
}

async function sendCommand(cmd) {
    if (!isConnected || !writer) {
        logToTerminal("Cannot send: Not connected", "error");
        return;
    }

    // Add newline for CNC
    const formattedCmd = cmd.trim() + "\n";
    logToTerminal(`TX: ${cmd.trim()}`, "tx");

    try {
        await writer.write(formattedCmd);
    } catch (e) {
        logToTerminal(`Write error: ${e.message}`, "error");
    }
}

function handleIncomingMessage(msg) {
    // GRBL typical OK response
    if (msg.toLowerCase() === 'ok') {
        if (isJobRunning && isWaitingForOk) {
            isWaitingForOk = false;
            sendNextGcodeLine();
        }
    }
}

// --- Translator Logic ---

// Auto-wrap text at 28 characters per line while typing
textInput.addEventListener('input', () => {
    const maxChars = 28;
    const cursorPos = textInput.selectionStart;
    const lines = textInput.value.split('\n');
    let modified = false;

    const wrappedLines = lines.map(line => {
        if (line.length > maxChars) {
            modified = true;
            return line.match(new RegExp(`.{1,${maxChars}}`, 'g')).join('\n');
        }
        return line;
    });

    if (modified) {
        textInput.value = wrappedLines.join('\n');
        textInput.selectionStart = textInput.selectionEnd = cursorPos + 1;
    }
});

btnTranslate.addEventListener('click', () => {
    const inputText = textInput.value;
    const inputArchivo = fileInput.files[0];
    //const urlBackend = 'http://127.0.0.1:5000/traducir';
    const urlBackend = '/traducir';

    brailleOutput.value = "Translating...";
    gcodePreview.value = "Generating G-Code...";
    btnStartJob.disabled = true;

    const formData = new FormData();

    if (inputArchivo) {
        formData.append('archivo', inputArchivo);
        hacerPeticion(urlBackend, { method: 'POST', body: formData });
    } else if (inputText.trim() !== "") {
        hacerPeticion(urlBackend, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ texto: inputText })
        });
    } else {
        brailleOutput.value = "Please enter text or upload a file.";
        gcodePreview.value = "";
    }
});

async function hacerPeticion(url, opciones) {
    try {
        const respuesta = await fetch(url, opciones);
        const datos = await respuesta.json();

        brailleOutput.value = datos.braille;
        gcodePreview.value = datos.gcode;

        // Prepare job
        gcodeLines = datos.gcode.split('\n').filter(line => line.trim().length > 0);
        if (gcodeLines.length > 0) {
            btnStartJob.disabled = false;
            logToTerminal(`Generated ${gcodeLines.length} lines of G-code`);
        }

    } catch (error) {
        brailleOutput.value = "Error connecting to server.";
        gcodePreview.value = "";
    }
}

// --- Job Control ---

btnStartJob.addEventListener('click', () => {
    if (!isConnected) {
        alert("Please connect to the machine first!");
        return;
    }
    if (!isJobRunning && !hasPaper) {
        alert("No paper detected! Please load a sheet before starting.");
        return;
    }

    if (!isJobRunning) {
        startJob();
    } else {
        stopJob();
    }
});

function startJob() {
    isJobRunning = true;
    currentLineIdx = 0;
    isWaitingForOk = false;

    btnStartJob.textContent = 'Stop Job';
    btnStartJob.style.backgroundColor = 'var(--danger)';

    jobStatus.textContent = 'Running...';
    sendNextGcodeLine();
}

function stopJob() {
    isJobRunning = false;
    isWaitingForOk = false;

    btnStartJob.textContent = 'Start Job';
    btnStartJob.style.backgroundColor = '';

    jobStatus.textContent = 'Stopped';
}

function sendNextGcodeLine() {
    if (!isJobRunning) return;

    if (currentLineIdx >= gcodeLines.length) {
        jobStatus.textContent = 'Job Complete!';
        isJobRunning = false;
        btnStartJob.textContent = 'Start Job';
        btnStartJob.style.backgroundColor = '';
        jobProgress.style.width = '100%';
        return;
    }

    // Update progress
    const progress = (currentLineIdx / gcodeLines.length) * 100;
    jobProgress.style.width = `${progress}%`;

    const line = gcodeLines[currentLineIdx].trim();

    // Skip empty lines or comments
    if (line.length === 0 || line.startsWith(';')) {
        currentLineIdx++;
        setTimeout(sendNextGcodeLine, 10); // Small delay to avoid stack overflow
        return;
    }

    isWaitingForOk = true;
    sendCommand(line);
    currentLineIdx++;
}

// --- Manual Controls ---

angleJogBtns.forEach(btn => {
    btn.addEventListener('click', () => {
        const axis = btn.getAttribute('data-axis');
        const dir = parseInt(btn.getAttribute('data-dir'));
        const angle = parseFloat(angleSelect.value);

        // Read per-axis calibration from UI inputs
        const mmPerRev = axis === 'X'
            ? parseFloat(document.getElementById('mmPerRevX').value)
            : parseFloat(document.getElementById('mmPerRevY').value);

        const mm = (angle / 360.0) * mmPerRev * dir;
        const cmd = `G91 G0 ${axis}${mm.toFixed(4)}`;
        sendCommand(cmd);
        logToTerminal(`Jog ${axis}${dir > 0 ? '+' : '-'} ${angle}° → ${mm.toFixed(4)}mm`);
    });
});

standardJogBtns.forEach(btn => {
    btn.addEventListener('click', () => {
        const cmd = btn.getAttribute('data-cmd');
        if (cmd) {
            sendCommand(cmd);
        }
    });
});

btnTestSolenoid.addEventListener('click', () => {
    // Fire solenoid by going down, then lift
    // G1 Z-0.6 (Fire), wait 100ms, G0 Z2 (Lift)
    sendCommand("G1 Z-0.6 F150");
    setTimeout(() => {
        sendCommand("G0 Z2.0");
    }, 150);
});

btnSendCmd.addEventListener('click', () => {
    const cmd = cmdInput.value;
    if (cmd) {
        sendCommand(cmd);
        cmdInput.value = '';
    }
});

cmdInput.addEventListener('keypress', (e) => {
    if (e.key === 'Enter') {
        btnSendCmd.click();
    }
});

// --- Terminal UI ---

function logToTerminal(text, type = "normal") {
    const div = document.createElement('div');
    div.textContent = text;

    if (type === "error") div.style.color = "var(--danger)";
    if (type === "success") div.style.color = "var(--success)";
    if (type === "warning") div.style.color = "orange";
    if (type === "tx") div.style.color = "#93c5fd"; // light blue for TX

    terminalOutput.appendChild(div);
    terminalOutput.scrollTop = terminalOutput.scrollHeight;
}

