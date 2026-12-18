// Standalone edge entry point. Keep the registry, provider and UI code out of this build.
import { gatewayCommand } from "./cli/gateway.js";
import { CliError } from "./config.js";

try {
  await gatewayCommand(process.argv.slice(2));
} catch (error) {
  console.error(error instanceof CliError ? error.message : "Cannot start gateway. Check arguments and listener address.");
  process.exitCode = 1;
}
