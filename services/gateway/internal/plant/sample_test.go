package plant

import (
	"testing"
	"time"

	"panel-line-sim/gateway/internal/registers"
)

// The registers of the reference run at 1.5 h, as the plant sent them.
func referenceRegisters() (input, holding []uint16) {
	input = make([]uint16, registers.InputCount)
	input[registers.InputMapVersion] = registers.MapVersion
	input[registers.InputStatus] = registers.StatusLockstep
	input[registers.InputSimTime], input[registers.InputSimTime+1] = 0x0052, 0x65C0 // 5 400 000 ms
	input[registers.InputStepCount+1] = 54000
	input[registers.InputOvenTemperature] = 33315
	input[registers.InputBeltTemperature] = 32815
	input[registers.InputBeltTemperature+1] = 33315
	input[registers.InputBeltTemperature+2] = 33316
	input[registers.InputSheetOvenExit] = 32718
	input[registers.InputSheetLaydown] = 32217
	input[registers.InputFaceBottomPressExit] = 33367
	input[registers.InputFaceTopPressExit] = 33367
	input[registers.InputCorePressExit] = 42412
	input[registers.InputCureMinPressExit] = 9036
	input[registers.InputCureCorePressExit] = 10000
	input[registers.InputOvenPower] = 1627
	input[registers.InputPressPower] = 306
	input[registers.InputPressPower+1] = 75
	input[registers.InputPressPower+2] = 58
	input[registers.InputLineSpeedActual] = 100
	input[registers.InputProducedLength+1] = 54000 // cm
	input[registers.InputOverruns] = 3
	input[registers.InputWorstLateness] = 12

	holding = []uint16{100, 5422, 766, 188, 145, 1, 0, 100, 50}
	return input, holding
}

func TestDecodesEveryRegister(t *testing.T) {
	input, holding := referenceRegisters()
	at := time.Date(2026, 12, 31, 12, 0, 0, 0, time.UTC)
	got, err := Decode(input, holding, at)
	if err != nil {
		t.Fatal(err)
	}
	want := Sample{
		WallTime:        at,
		SimTime:         5400,
		StepCount:       54000,
		Lockstep:        true,
		Oven:            60,
		Belt:            [3]float64{55, 60, 60.01},
		SheetOvenExit:   54.03,
		SheetLaydown:    49.02,
		FaceBottom:      60.52,
		FaceTop:         60.52,
		Core:            150.97,
		CureMin:         0.9036,
		CureCore:        1,
		OvenPower:       16.27,
		PressPower:      [3]float64{3.06, 0.75, 0.58},
		LineSpeed:       0.1,
		Produced:        540,
		Overruns:        3,
		WorstLatenessMs: 1.2,
		Commands: Commands{
			LineSpeed:   0.1,
			OvenHeater:  0.5422,
			PressHeater: [3]float64{0.0766, 0.0188, 0.0145},
			RunMode:     registers.ModeLockstep,
			TimeScale:   1,
			CommTimeout: 5,
		},
	}
	if got != want {
		t.Fatalf("got\n%+v\nwant\n%+v", got, want)
	}
}

func TestDecodesTheTimeoutBit(t *testing.T) {
	input, holding := referenceRegisters()
	input[registers.InputStatus] = registers.StatusCommTimeout
	got, err := Decode(input, holding, time.Time{})
	if err != nil || !got.CommTimeout || got.Lockstep {
		t.Fatalf("%+v, %v", got, err)
	}
}

// A plant with another register map would be decoded into nonsense.
func TestRefusesAnotherMapVersion(t *testing.T) {
	input, holding := referenceRegisters()
	input[registers.InputMapVersion] = registers.MapVersion + 1
	if _, err := Decode(input, holding, time.Time{}); err == nil {
		t.Fatal("accepted")
	}
}

func TestRefusesAnIncompleteImage(t *testing.T) {
	input, holding := referenceRegisters()
	if _, err := Decode(input[:10], holding, time.Time{}); err == nil {
		t.Fatal("short input accepted")
	}
	if _, err := Decode(input, holding[:3], time.Time{}); err == nil {
		t.Fatal("short holding accepted")
	}
}
