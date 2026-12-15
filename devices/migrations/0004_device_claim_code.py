import secrets

from django.db import migrations, models

ALPHABET = "ABCDEFGHJKMNPQRSTUVWXYZ23456789"


def fill_codes(apps, schema_editor):
    Device = apps.get_model("devices", "Device")
    used = set()
    for d in Device.objects.filter(claim_code=""):
        while True:
            raw = "".join(secrets.choice(ALPHABET) for _ in range(8))
            code = raw[:4] + "-" + raw[4:]
            if code not in used:
                break
        used.add(code)
        d.claim_code = code
        d.save(update_fields=["claim_code"])


class Migration(migrations.Migration):

    dependencies = [
        ("devices", "0003_device_owner"),
    ]

    operations = [
        migrations.AddField(
            model_name="device",
            name="claim_code",
            field=models.CharField(blank=True, db_index=True, default="", max_length=12),
        ),
        migrations.RunPython(fill_codes, migrations.RunPython.noop),
    ]
