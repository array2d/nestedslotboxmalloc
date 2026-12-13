const { readFileSync, writeFileSync } = require('node:fs')
const { resolve } = require('node:path')
const renderTikz = require('node-tikzjax').default
const { Resvg } = require('@resvg/resvg-js')
const { optimize } = require('svgo')

const fontDirectory = resolve(require.resolve('node-tikzjax/package.json'), '../css/bakoma/ttf')

async function renderFigures() {
    for (const name of ['slot-tree', 'node-pool', 'request-rounding']) {
        const figure = resolve(__dirname, name)
        const source = readFileSync(figure + '.tex', 'utf8')
        const drawing = await renderTikz(String.raw`\begin{document}
${source}
\end{document}`)
        const outlined = new Resvg(drawing, { font: { loadSystemFonts: false, fontDirs: [fontDirectory] } })
        const { data } = optimize(outlined.toString(), { plugins: ['preset-default', 'removeDimensions'] })
        writeFileSync(figure + '.svg', data + '\n')
    }
}

renderFigures()
