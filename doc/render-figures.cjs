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

function renderThroughput() {
    const counts = [1, 2, 4, 8, 16]
    const series = [
        ['nestedslotboxmalloc', '#1756A5', 'circle', 'none'],
        ['rbtree_best_fit', '#A63D07', 'square', '10 5'],
        ['simple_seq_fit', '#007568', 'triangle', '3 5']
    ]
    const drawing = [`<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1060 556" role="img" aria-labelledby="title description">
<title id="title">Median replacement throughput in a shared arena</title>
<desc id="description">Both panels use identical logarithmic scales. Sequential fit leads at one process. Nested slot boxes lead from two through sixteen processes. The right panel holds the aggregate live set constant.</desc>
<rect width="1060" height="556" fill="white"/>
<defs><circle id="circle" r="5.5"/><rect id="square" x="-5" y="-5" width="10" height="10"/><path id="triangle" d="M0 -7 L7 5 H-7 Z"/></defs>
<g font-family="Arial, Helvetica, sans-serif" font-size="18" fill="#18354C">`]
    const label = (x, y, value, anchor = 'middle', style = '') =>
        drawing.push(`<text x="${x}" y="${y}" text-anchor="${anchor}" ${style}>${value}</text>`)
    const marker = (shape, color, x, y) =>
        drawing.push(`<use href="#${shape}" x="${x}" y="${y}" fill="${color}" stroke="white" stroke-width="1.2"/>`)
    const height = value => +(135 + 348 * Math.log(32 / value) / Math.log(800)).toFixed(2)
    for (const [index, [name, color, shape, dash]] of series.entries()) {
        const left = [76, 432, 752][index]
        drawing.push(`<path d="M${left} 32h58" stroke="${color}" stroke-width="3" stroke-dasharray="${dash}"/>`)
        marker(shape, color, left + 29, 32)
        label(left + 72, 38, name, 'start', 'font-weight="600"')
    }
    label(530, 79, 'Million replacements per second · logarithmic scale')
    for (const [panel, title] of ['(a) 1,024 live objects per process', '(b) 1,024 live objects in total'].entries()) {
        const file = panel ? 'shared-memory-ablation.csv' : 'shared-memory.csv'
        const rows = readFileSync(resolve(__dirname, '../benchmark', file), 'utf8').trim().split('\n').slice(1)
            .filter(line => !panel || line.startsWith('fixed_total,'))
            .map(line => line.split(',').slice(panel))
        const left = 78 + panel * 524
        label(left, 119, title, 'start', 'font-weight="bold" font-size="21"')
        drawing.push(`<rect x="${left}" y="135" width="349" height="348" fill="#F5F8FB"/>`)
        for (const tick of [0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 20]) {
            const y = height(tick)
            drawing.push(`<path d="M${left} ${y}h349" stroke="#CFDBE4"/>`)
            label(left - 13, y + 6, tick, 'end')
        }
        const positions = counts.map((count, index) => left + 12 + index * 81)
        positions.forEach((x, index) => label(x, 509, counts[index]))
        label(left + 174, 540, 'Worker processes')
        for (const [name, color, shape, dash] of series) {
            const rates = counts.map(count => {
                const values = rows.filter(row => row[1] === name && +row[2] === count)
                    .map(row => 1000 * row[4] / row[5]).sort((a, b) => a - b)
                if (values.length !== 7) throw Error(`Expected seven rounds for ${name} at ${count} workers`)
                return values[3]
            })
            const points = positions.map((x, index) => [x, height(rates[index])])
            drawing.push(`<polyline points="${points.join(' ')}" fill="none" stroke="${color}" stroke-width="3" stroke-dasharray="${dash}"/>`)
            points.forEach(([x, y]) => marker(shape, color, x, y))
            const shift = panel ? { circle: 0, square: -7, triangle: 7 }[shape] : 0
            label(left + 354, height(rates[4]) + 6 + shift, rates[4].toFixed(3), 'start', `fill="${color}" font-weight="bold"`)
        }
    }
    drawing.push('</g></svg>')
    writeFileSync(resolve(__dirname, 'shared-memory-throughput.svg'), drawing.join('\n') + '\n')
}

renderThroughput()
renderFigures()
