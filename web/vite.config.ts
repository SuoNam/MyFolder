import { defineConfig } from 'vite'
import vue from '@vitejs/plugin-vue'
import { fileURLToPath, URL } from 'node:url'
import { readFileSync, readdirSync } from 'node:fs'
import { createRequire } from 'node:module'
import { dirname, join } from 'node:path'
import { PDF_ASSET_PATH } from './src/lib/file-preview'

const pdfRoot = dirname(createRequire(import.meta.url).resolve('pdfjs-dist/package.json'))
const pdfAssetFolders = ['cmaps', 'standard_fonts', 'wasm']
const pdfAssets = Object.fromEntries(pdfAssetFolders.map(folder => [
  folder, readdirSync(join(pdfRoot, folder), { withFileTypes: true }).filter(entry => entry.isFile()).map(entry => entry.name),
]))

// No dev proxy: the server sends Access-Control-Allow-Headers: * and allows PUT,
// so the browser calls https://api.myfolder.com.cn directly. Override the
// target with VITE_API_BASE at build time.
export default defineConfig({
  plugins: [vue(), {
    name: 'myfolder-pdf-preview-assets',
    generateBundle() {
      for (const [folder, names] of Object.entries(pdfAssets)) {
        for (const name of names) {
          this.emitFile({ type: 'asset', fileName: PDF_ASSET_PATH + folder + '/' + name, source: readFileSync(join(pdfRoot, folder, name)) })
        }
      }
      this.emitFile({ type: 'asset', fileName: PDF_ASSET_PATH + 'LICENSE', source: readFileSync(join(pdfRoot, 'LICENSE')) })
    },
    configureServer(server) {
      server.middlewares.use('/' + PDF_ASSET_PATH, (req, res, next) => {
        const match = req.url?.match(/^\/?(cmaps|standard_fonts|wasm)\/([\w.-]+)$/)
        if (!match || !pdfAssets[match[1]].includes(match[2])) { next(); return }
        res.setHeader('Content-Type', match[2].endsWith('.js') ? 'text/javascript' : match[2].endsWith('.wasm') ? 'application/wasm' : 'application/octet-stream')
        res.end(readFileSync(join(pdfRoot, match[1], match[2])))
      })
    },
  }],
  resolve: { alias: { '@': fileURLToPath(new URL('./src', import.meta.url)) } },
  build: { target: 'es2022' },
})
