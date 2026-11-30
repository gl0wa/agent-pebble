const board = document.querySelector("#board");
const status = document.querySelector("#install-status");
const installer = document.querySelector("#installer");
const releaseLink = document.querySelector("#release-link");

try {
  const response = await fetch("./manifest.json", { cache: "no-cache" });
  if (!response.ok) {
    throw new Error("Release manifest unavailable");
  }
  const release = await response.json();
  releaseLink.href = release.release_url;

  const canInstall = window.isSecureContext && navigator.serial?.requestPort;
  if (canInstall) {
    await import("./vendor/install-button.js");
  }

  function selectBoard() {
    const firmware = release.boards[board.value];
    installer.hidden = true;
    if (!firmware) {
      status.textContent = "This board is unavailable in the current release.";
      return;
    }
    if (!canInstall) {
      status.textContent = "Open this HTTPS page in desktop Chrome or Edge to use Web Serial.";
      return;
    }
    installer.manifest = new URL(firmware.manifest, response.url).href;
    status.textContent = "Ready to install " + release.version;
    installer.hidden = false;
  }

  board.addEventListener("change", selectBoard);
  board.disabled = false;
  selectBoard();
} catch {
  status.textContent = "Firmware could not be loaded. Try reloading or open GitHub releases.";
}
