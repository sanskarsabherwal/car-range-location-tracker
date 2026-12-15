# Range model (ML)

Predicts the driver's MPG for the range estimate (MS2 E5): trips 1–5 use the EPA
city/highway blend, and from trip 6 a scikit-learn `BayesianRidge` model trained on
past trips (avg speed, idle time, trip length), refit after every trip.

## Layout
| Path | What |
|---|---|
| `cloud/functions/shared/range_model.py` | Model code the cloud runs. Lives in the Function App so it deploys with it. |
| `cloud/ml/fake_drive.py` | Made-up 2008 Fit drive, one row per 10 s `tel` message; writes `data/fake_drive.csv`, used by the tests, `replay_drive.py` and the dashboard's demo drive. |
| `cloud/ml/replay_drive.py` | Sends the made-up drive to IoT Hub as the simulator device, as one or more trips, to test trip processing end to end. |
| `cloud/ml/tests/` | pytest tests. |
| `cloud/ml/evaluate.ipynb` | Walk-forward check that the estimate improves with trips (Success Criterion 4, T5). Reads `data/trips.csv` exported from `dbo.trips` (query in the notebook); without it, runs on a made-up driver, which is not evidence. |

The model is not saved to disk: refitting on a few dozen trips takes milliseconds, so
trip processing refits from the `trips` table each time.

## Setup (Windows, Python 3.11)
From the repo root:
```powershell
python -m venv .venv
.venv\Scripts\python -m pip install -r cloud\ml\requirements.txt
.venv\Scripts\python -m pytest
```
`pytest.ini` at the repo root puts `cloud/functions` on the import path, so tests and the
notebook import `shared.range_model` the same way the Function App does.

## Decided
- Train inside the trip-processing Function instead of Azure ML (no free tier, MS2 §2.3).
  A design change from MS2 to note in the paper.
- Only trips of at least 1 mile train the model and count toward the first 5 trips
  (`MIN_MODEL_TRIP_MI` in `cloud/functions/shared/trips.py`). Every trip is still stored.

## Accuracy notebook

```powershell
cd cloud\ml
..\..\.venv\Scripts\python -m jupyter notebook evaluate.ipynb
```
After the car tests, save the trips as `cloud/ml/data/trips.csv` (query in the notebook's
first cell) and run all cells. It replays the model trip by trip, as the trips Function does,
and reports the error of each trip's predicted MPG (range error in % is the same), EPA trips
1-5 against model trips 6 on. On the made-up driver: 8.1% for the EPA blend, 3.3% for the model.

## Open decisions (team)
- EPA blend formula for trips 1–5 (plan F1).
- Which features to predict the *next* trip with (e.g. recent averages).
