import { copyFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { build } from "esbuild";

const root = fileURLToPath(new URL("../", import.meta.url));
await build({
  absWorkingDir: root,
  entryPoints: ["ui/app.ts"],
  outfile: "dist-ui/app.js",
  bundle: true,
  format: "esm",
  target: ["es2022"],
  minify: true,
});
await Promise.all(["index.html", "style.css"].map((file) =>
  copyFile(new URL(file, import.meta.url), new URL(`../dist-ui/${file}`, import.meta.url))));
