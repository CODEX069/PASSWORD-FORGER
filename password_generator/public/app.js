const form = document.getElementById("password-form");

if (form) {
  const saveNameInput = document.getElementById("save-name");
  const lengthRange = document.getElementById("length-range");
  const lengthNumber = document.getElementById("length-number");
  const lengthOutput = document.getElementById("length-output");
  const lowercaseInput = document.getElementById("include-lowercase");
  const uppercaseInput = document.getElementById("include-uppercase");
  const numbersInput = document.getElementById("include-numbers");
  const symbolsInput = document.getElementById("include-symbols");
  const generateButton = document.getElementById("generate-button");
  const copyButton = document.getElementById("copy-button");
  const passwordOutput = document.getElementById("password-output");
  const statusMessage = document.getElementById("status-message");

  const setStatus = (message, state = "") => {
    statusMessage.textContent = message;
    if (state) {
      statusMessage.dataset.state = state;
      return;
    }
    delete statusMessage.dataset.state;
  };

  const syncLength = (value) => {
    const numericValue = Number.parseInt(value, 10);
    const boundedValue = Number.isNaN(numericValue)
      ? 16
      : Math.min(64, Math.max(8, numericValue));

    lengthRange.value = String(boundedValue);
    lengthNumber.value = String(boundedValue);
    lengthOutput.textContent = String(boundedValue);
  };

  syncLength(lengthRange.value);

  lengthRange.addEventListener("input", () => syncLength(lengthRange.value));
  lengthNumber.addEventListener("input", () => syncLength(lengthNumber.value));

  form.addEventListener("submit", async (event) => {
    event.preventDefault();

    if (![lowercaseInput, uppercaseInput, numbersInput, symbolsInput].some((input) => input.checked)) {
      setStatus("Select at least one character type before generating a password.", "error");
      return;
    }

    generateButton.disabled = true;
    copyButton.disabled = true;
    setStatus("Generating password...", "");

    const params = new URLSearchParams();
    params.set("save_name", saveNameInput.value.trim());
    params.set("length", lengthRange.value);
    params.set("include_lowercase", lowercaseInput.checked ? "1" : "0");
    params.set("include_uppercase", uppercaseInput.checked ? "1" : "0");
    params.set("include_numbers", numbersInput.checked ? "1" : "0");
    params.set("include_symbols", symbolsInput.checked ? "1" : "0");

    try {
      const response = await fetch("/api/generate", {
        method: "POST",
        headers: {
          "Content-Type": "application/x-www-form-urlencoded;charset=UTF-8"
        },
        body: params.toString()
      });

      const payload = await response.json();

      if (!response.ok) {
        setStatus(payload.message || "Password generation failed.", "error");
        passwordOutput.textContent = "No password generated yet.";
        return;
      }

      passwordOutput.textContent = payload.password;
      copyButton.disabled = false;
      setStatus(payload.message || "Password generated.", payload.saved ? "success" : "");
    } catch (error) {
      setStatus("The local C server is not reachable right now.", "error");
    } finally {
      generateButton.disabled = false;
    }
  });

  copyButton.addEventListener("click", async () => {
    const password = passwordOutput.textContent;

    if (!password || password === "No password generated yet.") {
      return;
    }

    try {
      await navigator.clipboard.writeText(password);
      setStatus("Password copied to the clipboard.", "success");
    } catch (error) {
      setStatus("Copy failed. Select the password manually and copy it.", "error");
    }
  });
}
