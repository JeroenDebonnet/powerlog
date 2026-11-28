import pandas as pd
import plotly.graph_objects as go


def prepare_daily_energy_data(df, month):
	df = df.copy()
	df["date"] = pd.to_datetime(df["date"], errors="coerce")
	df = df.dropna(subset=["date"]).sort_values("date")

	# Computed before month filtering so the first day can use the last day of the previous month.
	previous_is_yesterday = df["date"].diff().eq(pd.Timedelta(days=1))
	for name, columns in (
		("meter_consumption_kwh", ("t1_consumption_meter_kwh", "t2_consumption_meter_kwh")),
		("meter_injection_kwh", ("t1_injection_meter_kwh", "t2_injection_meter_kwh")),
	):
		total = sum(pd.to_numeric(df[column], errors="coerce") for column in columns)
		df[name] = total.diff().where(previous_is_yesterday)

	return df[df["date"].dt.strftime("%Y-%m") == month]


def build_daily_energy_graph(df, month):
	"""Build a bar chart of daily consumption and injection for one month (YYYY-MM)."""
	df = prepare_daily_energy_data(df, month)

	figure = go.Figure([
		go.Bar(
			x=df["date"],
			y=pd.to_numeric(df["total_consumption_kwh"], errors="coerce"),
			name="Verbruik",
			marker_color="#dc2626",
		),
		go.Bar(
			x=df["date"],
			y=pd.to_numeric(df["total_injection_kwh"], errors="coerce"),
			name="Injectie",
			marker_color="#16a34a",
		),
		go.Bar(
			x=df["date"],
			y=df["meter_consumption_kwh"],
			name="Meter consumption",
			marker_color="#f87171",
		),
		go.Bar(
			x=df["date"],
			y=df["meter_injection_kwh"],
			name="Meter injection",
			marker_color="#4ade80",
		),
	])
	figure.update_layout(
		title=f"Dagelijkse energie {month}",
		barmode="group",
		xaxis_title="Dag",
		yaxis_title="Energie (kWh)",
		hovermode="x unified",
		margin={"l": 60, "r": 30, "t": 60, "b": 60},
		uirevision=month,
	)
	figure.update_xaxes(type="date", tickformat="%d", dtick=86400000)
	return figure
