const { readFileSync, writeFileSync } = require('node:fs')
const { resolve } = require('node:path')
const renderTikz = require('node-tikzjax').default
const { Resvg } = require('@resvg/resvg-js')
const { optimize } = require('svgo')

const fontDirectory = resolve(require.resolve('node-tikzjax/package.json'), '../css/bakoma/ttf')

async function renderFigures() {
    const directory = resolve(__dirname, 'overleaf')
    for (const name of ['slot-tree', 'node-pool', 'request-rounding', 'shared-memory-throughput']) {
        const source = readFileSync(resolve(directory, name + '.tex'), 'utf8')
        const drawing = await renderTikz(String.raw`\begin{document}
${source}
\end{document}`)
        const outlined = new Resvg(drawing, { font: { loadSystemFonts: false, fontDirs: [fontDirectory] } })
        const { data } = optimize(outlined.toString(), { plugins: ['preset-default', 'removeDimensions'] })
        writeFileSync(resolve(directory, 'extra', name + '.svg'), data + '\n')
    }
}

renderFigures()
