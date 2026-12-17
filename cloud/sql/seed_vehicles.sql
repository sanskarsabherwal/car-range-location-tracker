/*
File:        seed_vehicles.sql
Module:      cloud / sql
Description: Vehicle lookup rows (E5, E11) and the simulator device. Run after schema.sql.
Author(s):   Evan Sipple
Created:     2026-11-30
Revision:    0.1, 2026-11-30, 2008 Honda Fit and sim-0001

EPA ratings: FuelEconomy.gov Web Services (MS2 ref [3]), vehicle IDs 24920, 24921, 24922,
fetched 2026-11-30 (city08 / highway08). The trim text is FuelEconomy.gov's transmission
label, since it lists the Fit by transmission, not by trim name. (S5) is the Fit Sport's
automatic with paddle shifters.

Tank size: 10.8 US gal, from the capacities table in Honda's 2008 Fit owner's manual
(Specifications), also listed by Edmunds. FuelEconomy.gov does not list tank capacity.
*/

INSERT INTO dbo.vehicles ([year], make, model, [trim], tank_gal, epa_city, epa_hwy)
VALUES
    (2008, N'Honda', N'Fit', N'Auto 5-spd',     10.8, 27, 34),
    (2008, N'Honda', N'Fit', N'Auto (S5)',      10.8, 27, 33),
    (2008, N'Honda', N'Fit', N'Manual 5-spd',   10.8, 28, 34);

/* Laptop simulator (plan C), linked to the Fit so trip processing has EPA numbers to use.
   The real board is added by hand: see One-time setup in cloud/functions/README.md. */
INSERT INTO dbo.devices (device_id, vehicle_id)
SELECT 'sim-0001', vehicle_id
FROM dbo.vehicles
WHERE [year] = 2008 AND make = N'Honda' AND model = N'Fit' AND [trim] = N'Auto 5-spd';
