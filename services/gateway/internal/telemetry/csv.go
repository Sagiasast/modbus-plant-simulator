package telemetry

import (
	"bufio"
	"fmt"
	"io"
	"time"

	"panel-line-sim/gateway/internal/plant"
)

// Recorder writes every sample as one line of CSV.
type Recorder struct {
	w      *bufio.Writer
	header bool
}

// NewRecorder writes to w. The header line goes out with the first sample.
func NewRecorder(w io.Writer) *Recorder { return &Recorder{w: bufio.NewWriter(w)} }

const csvHeader = "wall_time,sim_time_s,step_count,lockstep,comm_timeout," +
	"oven_c,belt0_c,belt1_c,belt2_c,sheet_oven_exit_c,sheet_laydown_c," +
	"face_bottom_press_exit_c,face_top_press_exit_c,core_press_exit_c," +
	"cure_min_press_exit,cure_core_press_exit," +
	"oven_power_kw,press0_power_kw,press1_power_kw,press2_power_kw," +
	"line_speed_m_s,produced_m," +
	"cmd_line_speed_m_s,cmd_oven_heater,cmd_press0_heater,cmd_press1_heater,cmd_press2_heater," +
	"sp_line_speed_m_s,sp_oven_c,sp_belt0_c,sp_belt1_c,sp_belt2_c," +
	"foam_laydown,foam_press_exit," +
	"panels_cut,panels_rejected,panel_length_m\n"

func flag(b bool) int {
	if b {
		return 1
	}
	return 0
}

// setpointFields are the five setpoint columns, empty while none are set.
func setpointFields(s *plant.Setpoints) string {
	if s == nil {
		return ",,,,"
	}
	return fmt.Sprintf("%.3f,%.2f,%.2f,%.2f,%.2f", s.LineSpeed, s.Oven, s.Belt[0], s.Belt[1], s.Belt[2])
}

// Write appends one sample and flushes it, so the file is complete up to the
// last sample even if the gateway is killed.
func (r *Recorder) Write(s plant.Sample) error {
	if !r.header {
		r.w.WriteString(csvHeader)
		r.header = true
	}
	fmt.Fprintf(r.w, "%s,%.1f,%d,%d,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.4f,%.4f,"+
		"%.2f,%.2f,%.2f,%.2f,%.3f,%.2f,%.3f,%.4f,%.4f,%.4f,%.4f,%s,%s,%s,%d,%d,%.2f\n",
		s.WallTime.UTC().Format(time.RFC3339Nano), s.SimTime, s.StepCount, flag(s.Lockstep), flag(s.CommTimeout),
		s.Oven, s.Belt[0], s.Belt[1], s.Belt[2], s.SheetOvenExit, s.SheetLaydown,
		s.FaceBottom, s.FaceTop, s.Core, s.CureMin, s.CureCore,
		s.OvenPower, s.PressPower[0], s.PressPower[1], s.PressPower[2],
		s.LineSpeed, s.Produced,
		s.Commands.LineSpeed, s.Commands.OvenHeater,
		s.Commands.PressHeater[0], s.Commands.PressHeater[1], s.Commands.PressHeater[2],
		setpointFields(s.Setpoints), s.FoamLaydown, s.FoamPressExit,
		s.PanelsCut, s.PanelsRejected, s.PanelLength)
	return r.w.Flush()
}
