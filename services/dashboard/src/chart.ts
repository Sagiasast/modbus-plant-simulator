// A line chart over the time of the line, drawn as SVG by hand: the charts of
// this page are few and alike, and a library would be most of the download.
//
// Each chart has one axis and one unit. Every series has a fixed colour that
// belongs to the thing it measures, the same on every chart. A setpoint is
// drawn dashed in the colour of what it is a setpoint for.

import { type Point, type Sample, clock, extent, thin, ticks, timeTicks } from "./model.js";

export interface Series {
  name: string;
  /** Name of the CSS custom property that holds the colour, like --series-1. */
  color: string;
  value: (sample: Sample) => number;
  /** What the value should be, drawn dashed. */
  setpoint?: (sample: Sample) => number | null;
}

export interface ChartOptions {
  title: string;
  /** Said once, in the title line: the axis carries bare numbers. */
  unit: string;
  series: Series[];
  /** Fixed range of the axis. Without one it follows the data. */
  range?: [number, number];
  /** Values the axis never goes beyond when it follows the data. */
  bounds?: [number, number];
  /** The narrowest range the axis may zoom in to, in the unit of the chart. */
  least: number;
  format: (value: number) => string;
}

const SVG = "http://www.w3.org/2000/svg";
const HEIGHT = 220;
const MARGIN = { top: 10, right: 12, bottom: 24, left: 44 };
const TABLE_ROWS = 12;

function svg<K extends keyof SVGElementTagNameMap>(
  name: K,
  attributes: Record<string, string | number> = {},
): SVGElementTagNameMap[K] {
  const element = document.createElementNS(SVG, name);
  for (const [key, value] of Object.entries(attributes)) {
    element.setAttribute(key, String(value));
  }
  return element;
}

function html<K extends keyof HTMLElementTagNameMap>(
  name: K,
  className = "",
  text = "",
): HTMLElementTagNameMap[K] {
  const element = document.createElement(name);
  if (className !== "") {
    element.className = className;
  }
  if (text !== "") {
    element.textContent = text;
  }
  return element;
}

function path(points: Point[], x: (t: number) => number, y: (v: number) => number): string {
  let out = "";
  for (const [i, point] of points.entries()) {
    out += `${i === 0 ? "M" : "L"}${x(point.t).toFixed(1)},${y(point.v).toFixed(1)}`;
  }
  return out;
}

export class LineChart {
  private readonly root: HTMLElement;
  private readonly plot: SVGSVGElement;
  private readonly legendValues: HTMLElement[] = [];
  private readonly tooltip: HTMLElement;
  private readonly table: HTMLTableElement;
  private readonly details: HTMLDetailsElement;

  private samples: Sample[] = [];
  private t0 = 0;
  private t1 = 1;
  private width = 600;
  /** The sample under the pointer or the keyboard cursor, if any. */
  private picked: number | null = null;

  constructor(
    parent: HTMLElement,
    private readonly options: ChartOptions,
  ) {
    this.root = html("section", "card chart");

    const head = html("div", "chart-head");
    const title = html("h2", "", options.title);
    title.append(html("span", "unit", options.unit));
    head.append(title);

    const legend = html("ul", "legend");
    for (const series of options.series) {
      const item = html("li");
      const key = html("span", "key");
      key.style.background = `var(${series.color})`;
      const value = html("strong", "", "–");
      this.legendValues.push(value);
      item.append(key, html("span", "", series.name), value);
      legend.append(item);
    }
    if (options.series.some((series) => series.setpoint !== undefined)) {
      const item = html("li", "legend-note");
      item.append(html("span", "key dashed"), html("span", "", "setpoint"));
      legend.append(item);
    }
    head.append(legend);

    const frame = html("div", "chart-frame");
    this.plot = svg("svg", { height: HEIGHT, role: "img", tabindex: 0 });
    this.plot.setAttribute(
      "aria-label",
      `${options.title}, ${options.unit}, over the time of the line. ` +
        "Left and right arrow keys read the values.",
    );
    this.tooltip = html("div", "tooltip");
    this.tooltip.hidden = true;
    frame.append(this.plot, this.tooltip);

    this.details = html("details", "table-view");
    this.details.append(html("summary", "", "Table"));
    this.table = html("table");
    this.details.append(this.table);
    this.details.addEventListener("toggle", () => this.drawTable());

    this.root.append(head, frame, this.details);
    parent.append(this.root);

    this.plot.addEventListener("pointermove", (event) => this.pickAt(event.clientX));
    this.plot.addEventListener("pointerleave", () => this.pick(null));
    this.plot.addEventListener("blur", () => this.pick(null));
    this.plot.addEventListener("keydown", (event) => this.onKey(event));
    new ResizeObserver(() => this.draw()).observe(frame);
  }

  /** Shows these samples, oldest first, on a time axis from t0 to t1. */
  update(samples: Sample[], t0: number, t1: number): void {
    // Keep the picked moment under the cursor while new samples arrive.
    const pickedTime = this.picked === null ? null : this.samples[this.picked]?.sim_time_s;
    this.samples = samples;
    this.t0 = t0;
    this.t1 = t1;
    this.picked = pickedTime == null ? null : this.nearest(pickedTime);
    this.draw();
    if (this.details.open) {
      this.drawTable();
    }
  }

  private x(t: number): number {
    const inner = this.width - MARGIN.left - MARGIN.right;
    return MARGIN.left + ((t - this.t0) / (this.t1 - this.t0)) * inner;
  }

  private nearest(time: number): number | null {
    if (this.samples.length === 0) {
      return null;
    }
    let low = 0;
    let high = this.samples.length - 1;
    while (low < high) {
      const middle = (low + high) >> 1;
      if ((this.samples[middle] as Sample).sim_time_s < time) {
        low = middle + 1;
      } else {
        high = middle;
      }
    }
    const before = this.samples[low - 1];
    const after = this.samples[low] as Sample;
    return before !== undefined && time - before.sim_time_s < after.sim_time_s - time ? low - 1 : low;
  }

  private pickAt(clientX: number): void {
    const box = this.plot.getBoundingClientRect();
    const inner = this.width - MARGIN.left - MARGIN.right;
    const time = this.t0 + ((clientX - box.left - MARGIN.left) / inner) * (this.t1 - this.t0);
    this.pick(this.nearest(time));
  }

  private onKey(event: KeyboardEvent): void {
    const last = this.samples.length - 1;
    if (last < 0) {
      return;
    }
    // One press moves about one pixel column, so a long history is walkable.
    const stride = Math.max(1, Math.round(this.samples.length / (this.width - MARGIN.left - MARGIN.right)));
    const from = this.picked ?? last;
    let to: number;
    switch (event.key) {
      case "ArrowLeft":
        to = this.picked === null ? last : from - stride;
        break;
      case "ArrowRight":
        to = from + stride;
        break;
      case "Home":
        to = 0;
        break;
      case "End":
        to = last;
        break;
      case "Escape":
        this.pick(null);
        return;
      default:
        return;
    }
    event.preventDefault();
    this.pick(Math.min(last, Math.max(0, to)));
  }

  private pick(index: number | null): void {
    if (index !== this.picked) {
      this.picked = index;
      this.draw();
    }
  }

  private draw(): void {
    const frame = this.plot.parentElement as HTMLElement;
    this.width = Math.max(240, frame.clientWidth);
    this.plot.setAttribute("width", String(this.width));
    this.plot.setAttribute("viewBox", `0 0 ${this.width} ${HEIGHT}`);
    this.plot.replaceChildren();

    const { series, range, bounds, least, format } = this.options;
    const inner = this.width - MARGIN.left - MARGIN.right;
    const bottom = HEIGHT - MARGIN.bottom;

    // The lines, thinned to what this width can show.
    const lines = series.map((one) => {
      const values: Point[] = [];
      const setpoints: Point[] = [];
      for (const sample of this.samples) {
        values.push({ t: sample.sim_time_s, v: one.value(sample) });
        const setpoint = one.setpoint?.(sample);
        if (setpoint != null) {
          setpoints.push({ t: sample.sim_time_s, v: setpoint });
        }
      }
      return {
        values: thin(values, this.t0, this.t1, Math.round(inner / 2)),
        setpoints: thin(setpoints, this.t0, this.t1, Math.round(inner / 2)),
      };
    });

    const [low, high] =
      range ?? extent(lines.flatMap((line) => [...line.values, ...line.setpoints].map((p) => p.v)), least, bounds);
    const y = (value: number): number => bottom - ((value - low) / (high - low)) * (bottom - MARGIN.top);
    const x = (t: number): number => this.x(t);

    // Grid and axes stay in the background: hairlines and small grey labels.
    for (const mark of ticks(low, high, 4)) {
      this.plot.append(
        svg("line", { class: "grid", x1: MARGIN.left, x2: this.width - MARGIN.right, y1: y(mark), y2: y(mark) }),
      );
      const label = svg("text", { class: "tick", x: MARGIN.left - 8, y: y(mark), dy: "0.32em", "text-anchor": "end" });
      label.textContent = format(mark);
      this.plot.append(label);
    }
    this.plot.append(
      svg("line", { class: "axis", x1: MARGIN.left, x2: this.width - MARGIN.right, y1: bottom, y2: bottom }),
    );
    for (const mark of timeTicks(this.t0, this.t1, Math.max(2, Math.floor(inner / 110)))) {
      if (mark < 0) {
        continue; // before the plant was started
      }
      const label = svg("text", { class: "tick", x: x(mark), y: bottom + 16, "text-anchor": "middle" });
      label.textContent = clock(mark);
      this.plot.append(label);
    }

    // Setpoints under the measurements, so the measured line is never hidden.
    for (const [i, line] of lines.entries()) {
      const color = `var(${(series[i] as Series).color})`;
      if (line.setpoints.length > 1) {
        const dashed = svg("path", { class: "setpoint", d: path(line.setpoints, x, y) });
        dashed.style.stroke = color;
        this.plot.append(dashed);
      }
    }
    for (const [i, line] of lines.entries()) {
      const color = `var(${(series[i] as Series).color})`;
      if (line.values.length > 1) {
        const solid = svg("path", { class: "line", d: path(line.values, x, y) });
        solid.style.stroke = color;
        this.plot.append(solid);
      }
    }

    // The legend carries the values: of the picked moment, or the newest.
    const shown = this.picked === null ? this.samples[this.samples.length - 1] : this.samples[this.picked];
    for (const [i, one] of series.entries()) {
      (this.legendValues[i] as HTMLElement).textContent = shown === undefined ? "–" : format(one.value(shown));
    }

    if (this.samples.length === 0) {
      const empty = svg("text", { class: "empty", x: MARGIN.left + inner / 2, y: HEIGHT / 2, "text-anchor": "middle" });
      empty.textContent = "No samples yet";
      this.plot.append(empty);
    }

    this.drawPicked(x, y);
  }

  private drawPicked(x: (t: number) => number, y: (v: number) => number): void {
    const sample = this.picked === null ? undefined : this.samples[this.picked];
    if (sample === undefined) {
      this.tooltip.hidden = true;
      return;
    }
    const { series, format } = this.options;
    const at = x(sample.sim_time_s);
    this.plot.append(svg("line", { class: "crosshair", x1: at, x2: at, y1: MARGIN.top, y2: HEIGHT - MARGIN.bottom }));
    for (const one of series) {
      const dot = svg("circle", { class: "dot", cx: at, cy: y(one.value(sample)), r: 4 });
      dot.style.fill = `var(${one.color})`;
      this.plot.append(dot);
    }

    this.tooltip.replaceChildren(html("div", "tooltip-time", `Line time ${clock(sample.sim_time_s)}`));
    for (const one of series) {
      const row = html("div", "tooltip-row");
      const key = html("span", "key");
      key.style.background = `var(${one.color})`;
      row.append(key, html("strong", "", format(one.value(sample))), html("span", "", one.name));
      const setpoint = one.setpoint?.(sample);
      if (setpoint != null) {
        row.append(html("span", "tooltip-setpoint", `setpoint ${format(setpoint)}`));
      }
      this.tooltip.append(row);
    }
    this.tooltip.hidden = false;
    // Beside the crosshair, on the side that has room.
    const right = at + 12 + this.tooltip.offsetWidth <= this.width;
    this.tooltip.style.left = `${right ? at + 12 : at - 12 - this.tooltip.offsetWidth}px`;
    this.tooltip.style.top = `${MARGIN.top}px`;
  }

  /** The same data as numbers, for who cannot or would rather not read lines. */
  private drawTable(): void {
    if (!this.details.open) {
      return;
    }
    const { series, format, unit } = this.options;
    const head = html("tr");
    head.append(html("th", "", "Line time"));
    for (const one of series) {
      head.append(html("th", "", `${one.name} ${unit}`));
    }
    const rows: HTMLElement[] = [head];
    const count = Math.min(TABLE_ROWS, this.samples.length);
    for (let i = 0; i < count; i++) {
      const index = count === 1 ? 0 : Math.round((i * (this.samples.length - 1)) / (count - 1));
      const sample = this.samples[index] as Sample;
      const row = html("tr");
      row.append(html("td", "", clock(sample.sim_time_s)));
      for (const one of series) {
        row.append(html("td", "", format(one.value(sample))));
      }
      rows.push(row);
    }
    this.table.replaceChildren(...rows);
  }
}
