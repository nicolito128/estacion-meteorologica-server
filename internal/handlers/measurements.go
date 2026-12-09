package handlers

import (
	"encoding/json"
	"fmt"
	"io"
	"log"
	"math"
	"net"
	"net/http"
	"os"
	"strconv"
	"sync"
	"time"

	"github.com/nicolito128/estacion-meteorologica-server/internal/ucsv"
	"github.com/nicolito128/estacion-meteorologica-server/internal/uhttp"
)

type MeasurementKind string

const (
	// Dato desconocido (no debería ser necesario usarlo)
	UnknownMeasurement MeasurementKind = "unknown"
	// Obtenido por el sensor DHT22
	TempratureMeasurement MeasurementKind = "temperature"
	// Obtenido por el sensor DHT22
	HumidityMeasurement MeasurementKind = "humidity"
	// Obtenido por el pluviómetro
	PrecipitationMeasurement MeasurementKind = "precipitation"
	// Obtenido por el anemómetro
	WindSpeedMeasurement MeasurementKind = "wind_speed"
	// Obtenido por el sensor de presión barométrica
	SeaLevelMeasurement MeasurementKind = "sea_level"
	// Obtenido por el sensor de presión barométrica
	PressureMeasurement MeasurementKind = "pressure"
	// Obtenido por el sensor UV
	UVMeasurement MeasurementKind = "uv"
)

const (
	TemperatureFile   string = "data/temperature.csv"
	HumidityFile      string = "data/humidity.csv"
	PrecipitationFile string = "data/precipitation.csv"
	WindSpeedFile     string = "data/wind_speed.csv"
	SeaLevelFile      string = "data/sea_level.csv"
	PressureFile      string = "data/pressure.csv"
	UVFile            string = "data/uv.csv"
)

// Measurement representa una medición genérica de cualquier tipo.
type Measurement struct {
	Timestamp string  `json:"timestamp"`
	Host      string  `json:"host"`
	Value     float64 `json:"value"`
}

type MeasurementsStats struct {
	Count int     `json:"count"`
	Min   float64 `json:"min"`
	Avg   float64 `json:"avg"`
	Max   float64 `json:"max"`
}

type MeasurementsDataResponse struct {
	Kind  MeasurementKind    `json:"kind"`
	Stats *MeasurementsStats `json:"stats"`
	Data  []Measurement      `json:"data"`
}

type NewMeasurementDataBody struct {
	Value *float64 `json:"value"`
}

const (
	defaultLimit = 100
	maxLimit     = 1000
)

// Rango físico válido [min, max] por tipo de medición. Todo lo de afuera se descarta.
var validRange = map[MeasurementKind][2]float64{
	TempratureMeasurement:    {-15, 50},
	HumidityMeasurement:      {0.1, 100}, // un 0 exacto es una lectura fallida del DHT22
	PressureMeasurement:      {870, 1085},
	SeaLevelMeasurement:      {-100, 1100},
	WindSpeedMeasurement:     {0, 150},
	UVMeasurement:            {0, 16},
	PrecipitationMeasurement: {0, 300},
}

func isValid(kind MeasurementKind, v float64) bool {
	r, ok := validRange[kind]
	return ok && !math.IsNaN(v) && !math.IsInf(v, 0) && v >= r[0] && v <= r[1]
}

// store mantiene las mediciones en memoria; el CSV solo se lee al iniciar y se agrega al final.
type store struct {
	mu            sync.RWMutex
	rows          []Measurement
	sum, min, max float64
}

func (s *store) add(m Measurement) {
	if len(s.rows) == 0 || m.Value < s.min {
		s.min = m.Value
	}
	if len(s.rows) == 0 || m.Value > s.max {
		s.max = m.Value
	}
	s.sum += m.Value
	s.rows = append(s.rows, m)
}

func loadStore(kind MeasurementKind) *store {
	if err := createFileIfNotExists(kind); err != nil {
		log.Printf("%s: %v", kind, err)
	}

	s := &store{}
	data, err := ucsv.ReadAll(getFilepathForMeasurementKind(kind))
	if err != nil {
		log.Printf("%s: error leyendo el archivo: %v", kind, err)
		return s
	}

	skipped := 0
	for i, line := range data {
		if i == 0 || len(line) != 3 { // encabezado o fila malformada
			continue
		}
		v, err := strconv.ParseFloat(line[2], 64)
		if err != nil || !isValid(kind, v) {
			skipped++
			continue
		}
		s.add(Measurement{Timestamp: line[0], Host: line[1], Value: v})
	}
	if skipped > 0 {
		log.Printf("%s: %d filas inválidas ignoradas", kind, skipped)
	}
	return s
}

func genericMeasurementHandler(kind MeasurementKind) http.HandlerFunc {
	st := loadStore(kind)
	path := getFilepathForMeasurementKind(kind)

	return func(w http.ResponseWriter, r *http.Request) {
		switch r.Method {
		case "GET":
			limit := defaultLimit
			if n, err := strconv.Atoi(r.URL.Query().Get("limit")); err == nil && n > 0 {
				limit = min(n, maxLimit)
			}

			st.mu.RLock()
			res := MeasurementsDataResponse{Kind: kind}
			res.Data = append([]Measurement{}, st.rows[max(0, len(st.rows)-limit):]...)
			if n := len(st.rows); n > 0 {
				res.Stats = &MeasurementsStats{Count: n, Min: st.min, Avg: st.sum / float64(n), Max: st.max}
			}
			st.mu.RUnlock()

			uhttp.WriteJSON(w, http.StatusOK, res)

		case "POST":
			var body NewMeasurementDataBody
			dec := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1024))
			dec.DisallowUnknownFields()
			if err := dec.Decode(&body); err != nil || body.Value == nil {
				http.Error(w, "cuerpo inválido: se espera {\"value\": <número>}", http.StatusBadRequest)
				return
			}

			if !isValid(kind, *body.Value) {
				log.Printf("Descartado %s fuera de rango: %v from %s", kind, *body.Value, r.RemoteAddr)
				http.Error(w, "valor fuera de rango", http.StatusUnprocessableEntity)
				return
			}

			host, _, err := net.SplitHostPort(r.RemoteAddr)
			if err != nil {
				host = r.RemoteAddr
			}
			m := Measurement{
				Timestamp: time.Now().Format(time.RFC3339),
				Host:      host,
				Value:     math.Round(*body.Value*10000) / 10000,
			}

			st.mu.Lock()
			err = ucsv.WriteLine(path, []string{m.Timestamp, m.Host, strconv.FormatFloat(m.Value, 'f', 4, 64)})
			if err == nil {
				st.add(m)
			}
			st.mu.Unlock()
			if err != nil {
				http.Error(w, err.Error(), http.StatusInternalServerError)
				return
			}

			log.Printf("New %s measurement: %v from %s", kind, m.Value, host)
			uhttp.WriteString(w, http.StatusOK, "OK")

		default:
			http.Error(w, "Method not allowed", http.StatusMethodNotAllowed)
		}
	}
}

func HandleTemperature() http.HandlerFunc {
	return genericMeasurementHandler(TempratureMeasurement)
}

func HandleHumidity() http.HandlerFunc {
	return genericMeasurementHandler(HumidityMeasurement)
}

func HandlePrecipitation() http.HandlerFunc {
	return genericMeasurementHandler(PrecipitationMeasurement)
}

func HandleWindSpeed() http.HandlerFunc {
	return genericMeasurementHandler(WindSpeedMeasurement)
}

func HandleSeaLevel() http.HandlerFunc {
	return genericMeasurementHandler(SeaLevelMeasurement)
}

func HandlePressure() http.HandlerFunc {
	return genericMeasurementHandler(PressureMeasurement)
}

func HandleUV() http.HandlerFunc {
	return genericMeasurementHandler(UVMeasurement)
}

func getFilepathForMeasurementKind(kind MeasurementKind) string {
	var path string
	switch kind {
	case TempratureMeasurement:
		path = TemperatureFile
	case HumidityMeasurement:
		path = HumidityFile
	case PrecipitationMeasurement:
		path = PrecipitationFile
	case WindSpeedMeasurement:
		path = WindSpeedFile
	case SeaLevelMeasurement:
		path = SeaLevelFile
	case PressureMeasurement:
		path = PressureFile
	case UVMeasurement:
		path = UVFile
	}

	return path
}

func createFileIfNotExists(kind MeasurementKind) error {
	path := getFilepathForMeasurementKind(kind)

	if _, err := os.Stat(path); err == nil {
		return nil
	}

	exfile, err := os.Open(path + ".example")
	if err != nil {
		return fmt.Errorf("error opening example file: %w", err)
	}
	defer exfile.Close()

	of, err := os.Create(path)
	if err != nil {
		return fmt.Errorf("error creating file: %w", err)
	}
	defer of.Close()

	if _, err = io.Copy(of, exfile); err != nil {
		return fmt.Errorf("error copying example file: %w", err)
	}
	return nil
}
