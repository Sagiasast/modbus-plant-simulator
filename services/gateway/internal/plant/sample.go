// Package plant turns the plant's registers into engineering values.
package plant

import (
	"fmt"
	"math"
	"time"

	"panel-line-sim/gateway/internal/registers"
)

// Sample is the state of the line at one moment: every measurement of the
// plant and the commands it is working with. This is what the gateway serves
// and records.
//
// Temperatures are in degrees Celsius, powers in kW, heater commands and cure
// as fractions from 0 to 1.
type Sample struct {
	WallTime time.Time `json:"wall_time"`

	SimTime      float64 `json:"sim_time_s"`
	StepCount    uint32  `json:"step_count"`
	StepsPending uint16  `json:"steps_pending"`
	Lockstep     bool    `json:"lockstep"`
	CommTimeout  bool    `json:"comm_timeout"` // the plant has forced its heaters off

	Oven            float64                       `json:"oven_c"`
	Belt            [registers.PressZones]float64 `json:"belt_c"`
	SheetOvenExit   float64                       `json:"sheet_oven_exit_c"`
	SheetLaydown    float64                       `json:"sheet_laydown_c"`
	FaceBottom      float64                       `json:"face_bottom_press_exit_c"`
	FaceTop         float64                       `json:"face_top_press_exit_c"`
	Core            float64                       `json:"core_press_exit_c"`
	CureMin         float64                       `json:"cure_min_press_exit"`
	CureCore        float64                       `json:"cure_core_press_exit"`
	OvenPower       float64                       `json:"oven_power_kw"`
	PressPower      [registers.PressZones]float64 `json:"press_power_kw"`
	LineSpeed       float64                       `json:"line_speed_m_s"`
	Produced        float64                       `json:"produced_m"`
	Overruns        uint16                        `json:"overruns"`
	WorstLatenessMs float64                       `json:"worst_lateness_ms"`
	Commands        Commands                      `json:"commands"`
}

// Commands are the holding registers: what the controller has asked for and
// how the plant is set up.
type Commands struct {
	LineSpeed   float64                       `json:"line_speed_m_s"`
	OvenHeater  float64                       `json:"oven_heater"`
	PressHeater [registers.PressZones]float64 `json:"press_heater"`
	RunMode     uint16                        `json:"run_mode"`
	TimeScale   float64                       `json:"time_scale"`
	CommTimeout float64                       `json:"comm_timeout_s"`
}

const zeroCelsius = 273.15

// round keeps n decimals: a register has a fixed resolution, and the float
// arithmetic of the conversion should not add digits to it.
func round(value float64, decimals int) float64 {
	p := math.Pow(10, float64(decimals))
	return math.Round(value*p) / p
}

func celsius(raw uint16) float64 {
	return round(float64(raw)/registers.TemperatureScale-zeroCelsius, 2)
}

func word32(raw []uint16, at int) uint32 {
	return uint32(raw[at])<<16 | uint32(raw[at+1]) // high word first
}

// Decode converts a full image of input and holding registers.
func Decode(input, holding []uint16, at time.Time) (Sample, error) {
	if len(input) != registers.InputCount || len(holding) != registers.HoldingCount {
		return Sample{}, fmt.Errorf("plant: got %d input and %d holding registers, want %d and %d",
			len(input), len(holding), registers.InputCount, registers.HoldingCount)
	}
	if input[registers.InputMapVersion] != registers.MapVersion {
		return Sample{}, fmt.Errorf("plant: register map version %d, this gateway speaks version %d",
			input[registers.InputMapVersion], registers.MapVersion)
	}
	status := input[registers.InputStatus]
	s := Sample{
		WallTime:        at,
		SimTime:         float64(word32(input, registers.InputSimTime)) / registers.SimTimeScale,
		StepCount:       word32(input, registers.InputStepCount),
		StepsPending:    input[registers.InputStepsPending],
		Lockstep:        status&registers.StatusLockstep != 0,
		CommTimeout:     status&registers.StatusCommTimeout != 0,
		Oven:            celsius(input[registers.InputOvenTemperature]),
		SheetOvenExit:   celsius(input[registers.InputSheetOvenExit]),
		SheetLaydown:    celsius(input[registers.InputSheetLaydown]),
		FaceBottom:      celsius(input[registers.InputFaceBottomPressExit]),
		FaceTop:         celsius(input[registers.InputFaceTopPressExit]),
		Core:            celsius(input[registers.InputCorePressExit]),
		CureMin:         float64(input[registers.InputCureMinPressExit]) / registers.FractionScale,
		CureCore:        float64(input[registers.InputCureCorePressExit]) / registers.FractionScale,
		OvenPower:       round(float64(input[registers.InputOvenPower])/registers.PowerScale/1000, 2),
		LineSpeed:       float64(input[registers.InputLineSpeedActual]) / registers.SpeedScale,
		Produced:        float64(word32(input, registers.InputProducedLength)) / registers.LengthScale,
		Overruns:        input[registers.InputOverruns],
		WorstLatenessMs: round(float64(input[registers.InputWorstLateness])/registers.LatenessScale*1000, 1),
		Commands: Commands{
			LineSpeed:   float64(holding[registers.HoldingLineSpeed]) / registers.SpeedScale,
			OvenHeater:  float64(holding[registers.HoldingOvenHeater]) / registers.FractionScale,
			RunMode:     holding[registers.HoldingRunMode],
			TimeScale:   float64(holding[registers.HoldingTimeScale]) / registers.TimeScaleScale,
			CommTimeout: float64(holding[registers.HoldingCommTimeout]) / registers.TimeoutScale,
		},
	}
	for z := 0; z < registers.PressZones; z++ {
		s.Belt[z] = celsius(input[registers.InputBeltTemperature+z])
		s.PressPower[z] = round(float64(input[registers.InputPressPower+z])/registers.PowerScale/1000, 2)
		s.Commands.PressHeater[z] = float64(holding[registers.HoldingPressHeater+z]) / registers.FractionScale
	}
	return s, nil
}
