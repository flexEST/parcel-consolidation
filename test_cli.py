import json
import os
import random
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent
ORDERS = "order_id,ship_to_key,service,weight_grams,solo\n"
TARIFFS = "service,max_weight_grams,cost_cents\n"


class ParcelTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.work.cleanup)
        cls.exe = Path(cls.work.name)/"parcel-plan"
        subprocess.run([os.environ.get("CXX","c++"),"-std=c++17","-O2","-Wall","-Wextra",
                        "-Wpedantic","-Werror",ROOT/"main.cpp","-o",cls.exe],check=True)

    def run_cli(self, orders=None, tariffs=None, machine=True):
        with tempfile.TemporaryDirectory() as out:
            o,t = Path(out)/"orders.csv",Path(out)/"tariffs.csv"
            o.write_text(orders if orders is not None else (ROOT/"examples/orders.csv").read_text(),encoding="utf-8")
            t.write_text(tariffs if tariffs is not None else (ROOT/"examples/tariffs.csv").read_text(),encoding="utf-8")
            return subprocess.run([self.exe,"--orders",o,"--tariffs",t]+(["--json"] if machine else []),
                                  capture_output=True,text=True,timeout=5)

    def checked(self, *args):
        result = self.run_cli(*args)
        self.assertEqual(result.returncode,0,result.stderr)
        return json.loads(result.stdout)

    def test_demo_cost_and_compatibility(self):
        report = self.checked()
        self.assertEqual((report["baseline_cents"],report["total_cents"],report["parcel_count"]),(3570,2320,5))
        self.assertEqual(report["savings_cents"],1250)
        self.assertEqual(len(report["groups"]),3)
        standard = next(g for g in report["groups"] if (g["ship_to_key"],g["service"])==("customer-A","standard"))
        self.assertIn(["A-07"],[p["order_ids"] for p in standard["parcels"]])
        self.assertEqual(sorted(p["weight_grams"] for p in standard["parcels"]),[400,1000,1000])
        self.assertIn("save 1250 cents",self.run_cli(machine=False).stdout)

    def test_greedy_first_fit_can_lose(self):
        weights = [6,5,3,2,2,2]
        orders = ORDERS + "".join(f"item{i},A,s,{w},false\n" for i,w in enumerate(weights))
        rpt = self.checked(orders,TARIFFS+"s,10,100\n")
        self.assertEqual((rpt["parcel_count"],rpt["total_cents"]),(2,200))

    def test_cost_beats_parcel_count_then_fewer_on_ties(self):
        orders = ORDERS+"x,A,s,4,false\ny,A,s,5,false\n"
        costly = self.checked(orders,TARIFFS+"s,5,300\ns,10,950\n")
        self.assertEqual((costly["parcel_count"],costly["total_cents"]),(2,600))
        tied = self.checked(orders,TARIFFS+"s,5,300\ns,10,600\n")
        self.assertEqual((tied["parcel_count"],tied["total_cents"]),(1,600))

    def test_exhaustive_small_partitions(self):
        randomizer = random.Random(42)
        schedule = [(4,2),(8,5),(10,6)]
        rates = TARIFFS + "".join(f"s,{w},{c}\n" for w,c in schedule)

        def brute(weights,bins=[]):
            if not weights:
                cost = sum(next(c for w,c in schedule if weight <= w) for weight in bins)
                return cost, len(bins)
            head,tail = weights[0],weights[1:]
            choices = [brute(tail,bins+[head])]
            for i, old in enumerate(bins):
                if old + head <= 10:
                    choices.append(brute(tail,bins[:i]+[old+head]+bins[i+1:]))
            return min(choices)

        for _ in range(24):
            weights = [randomizer.randint(1,10) for _ in range(randomizer.randint(1,7))]
            orders = ORDERS+"".join(f"i{i:02},A,s,{w},false\n" for i,w in enumerate(weights))
            rpt = self.checked(orders,rates)
            self.assertEqual((rpt["total_cents"],rpt["parcel_count"]),brute(weights),weights)

    def test_order_and_tariff_row_order_do_not_affect_plan(self):
        original = self.checked()
        orders = (ROOT/"examples/orders.csv").read_text().splitlines()
        rates = (ROOT/"examples/tariffs.csv").read_text().splitlines()
        self.assertEqual(original,self.checked(ORDERS+"\n".join(orders[:0:-1])+"\n",
                                              TARIFFS+"\n".join(rates[:0:-1])+"\n"))

    def test_invalid_and_oversize_records(self):
        simple_rates = TARIFFS+"s,10,100\n"
        simple_orders = ORDERS+"i,A,s,4,false\n"
        for o,t,msg in [
            (ORDERS+"i,A,s,0,false\n",simple_rates,"weight_grams"),
            (ORDERS+"i,A,s,11,false\n",simple_rates,"exceeds service weight"),
            (ORDERS+"i,A,missing,1,false\n",simple_rates,"unknown service"),
            (ORDERS+"i,A,s,1,yes\n",simple_rates,"solo must"),
            (simple_orders+"i,B,s,1,false\n",simple_rates,"duplicate order_id"),
            (simple_orders,TARIFFS+"s,10,100\ns,10,100\n","duplicate weight tier"),
            (simple_orders,TARIFFS+"s,5,100\ns,10,50\n","decreasing tier price"),
            (ORDERS+"".join(f"i{i},A,s,1,false\n" for i in range(17)),simple_rates,"more than 16"),
            (ORDERS+'i,"A,s,1,false\n',simple_rates,"unterminated"),
        ]:
            with self.subTest(message=msg):
                result = self.run_cli(o,t)
                self.assertEqual(result.returncode,1,result.stderr)
                self.assertIn(msg,result.stderr)
                self.assertEqual(result.stdout,"")

    def test_zero_price_and_only_solo(self):
        rates = TARIFFS+"s,10,0\n"
        orders = ORDERS+"a,A,s,1,true\nb,A,s,2,true\n"
        rpt = self.checked(orders,rates)
        self.assertEqual((rpt["total_cents"],rpt["parcel_count"]),(0,2))

    def test_quoted_destination(self):
        orders = '\ufeff' + ORDERS.strip() + '\r\n' + 'a,"Key, ""B""",s,1,false\r\n'
        rpt = self.checked(orders,TARIFFS+"s,10,100\n")
        self.assertEqual(rpt["groups"][0]["ship_to_key"], 'Key, "B"')


if __name__ == "__main__":
    unittest.main()
