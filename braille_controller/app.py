from flask import Flask, request, jsonify, send_from_directory
from flask_cors import CORS
import docx
import os

app = Flask(__name__, static_folder='.', static_url_path='')
CORS(app)

@app.route('/')
def index():
    return send_from_directory('.', 'dashboard.html')


BRAILLE_MAP = {
    'a': '⠁', 'b': '⠃', 'c': '⠉', 'd': '⠙', 'e': '⠑', 'f': '⠋', 'g': '⠛', 'h': '⠓', 
    'i': '⠊', 'j': '⠚', 'k': '⠅', 'l': '⠇', 'm': '⠍', 'n': '⠝', 'ñ': '⠌', 'o': '⠕', 
    'p': '⠏', 'q': '⠟', 'r': '⠗', 's': '⠎', 't': '⠞', 'u': '⠥', 'v': '⠧', 'w': '⠺', 
    'x': '⠭', 'y': '⠽', 'z': '⠵', ' ': ' ', 'á': '⠷', 'é': '⠮', 'í': '⠌', 'ó': '⠹', 'ú': '⠾'
}

import textwrap

def traducir_a_braille(texto, max_caracteres=28):
    lineas_formateadas = []
    
    # Respetamos los saltos de línea que ya traiga el texto original
    for parrafo in texto.splitlines():
        if parrafo.strip() == "":
            lineas_formateadas.append("")
        else:
            # Divide el párrafo en bloques de máximo 28 caracteres
            envueltas = textwrap.wrap(
                parrafo,
                width=max_caracteres,
                break_long_words=True,
                drop_whitespace=True
            )
            lineas_formateadas.extend(envueltas)
            
    texto_limitado = "\n".join(lineas_formateadas)
    return "".join(BRAILLE_MAP.get(c.lower(), c) for c in texto_limitado)

def generar_gcode(texto_braille):
    gcode = [
        "G21 ; Unidades en milimetros",
        "G90 ; Posicionamiento absoluto",
        "G92 X0 Y0 ; Establecer punto actual como inicio (Linea 1, Fila 1)"
    ]

    dot_dist_x = 2.5
    dot_dist_y_1 = 2.5  # Salto de Fila 1 (Superior) a Fila 2 (Medio)
    dot_dist_y_2 = 2.5  # Salto de Fila 2 (Medio) a Fila 3 (Inferior)
    cell_dist_x = 6.0
    line_dist_y = 7.5

    # Iniciamos en Y = 0.0 (el origen G92) y bajamos hacia -Y
    current_y = 0.0

    lineas = [l.rstrip('\r') for l in texto_braille.split('\n') if l.strip()]

    # Pre-tensado anti-backlash en Y: subir 2mm por encima de Y=0.0 para que
    # la primera pasada también entre bajando (-Y), igual que las filas 2 y 3.
    if lineas:
        y_overshoot = 2.0
        gcode.append(f"G0 Y{current_y + y_overshoot:.1f} ; Anti-backlash Y (aproximacion desde arriba)")

    # Pasadas bidireccionales (serpentina) bajando en Y (-Y):
    # (comentario, bit_izq, bit_der, invertir_x, salto_y)
    filas = [
        ("; --- Pasada 1: Fila Superior (Puntos 1 y 4, izq -> der) ---", 0, 3, False, -dot_dist_y_1),
        ("; --- Pasada 2: Fila del Medio (Puntos 2 y 5, der -> izq) ---", 1, 4, True,  -dot_dist_y_2),
        ("; --- Pasada 3: Fila Inferior (Puntos 3 y 6, izq -> der) ---", 2, 5, False, 0.0),
    ]

    for num_linea, linea in enumerate(lineas):
        gcode.append(f"\n; === LINEA DE TEXTO {num_linea + 1} ===")

        for comentario, bit_izq, bit_der, invertir_x, salto_y in filas:
            gcode.append(comentario)

            puntos_x = []
            cell_x = 0.0
            for char in linea:
                if 0x2800 <= ord(char) <= 0x28FF:
                    val = ord(char) - 0x2800
                    if val & (1 << bit_izq):
                        puntos_x.append(cell_x)
                    if val & (1 << bit_der):
                        puntos_x.append(cell_x + dot_dist_x)
                cell_x += cell_dist_x

            # Ordenar X ascendente (izq->der) o descendente (der->izq) para recorrido serpentina
            for px in sorted(puntos_x, reverse=invertir_x):
                gcode.append(f"G0 X{px:.1f} Y{current_y:.1f}")
                gcode.append("G0 Z-1.0")

            current_y += salto_y

        # Transición a la siguiente línea de texto: bajar Y y retornar X a 0.0
        current_y -= line_dist_y
        if num_linea < len(lineas) - 1:
            gcode.append(f"G0 X0.0 Y{current_y:.1f} ; Retorno al margen izquierdo para siguiente linea")

    gcode.append("\nG0 X0.0 Y0.0 ; Retornar cabezal al punto de inicio")
    gcode.append("M30 ; Fin del programa")

    return "\n".join(gcode)
    
@app.route('/traducir', methods=['POST'])
def traducir():
    texto = ""
    
    if 'archivo' in request.files:
        file = request.files['archivo']
        doc = docx.Document(file)
        texto = " ".join([p.text for p in doc.paragraphs if p.text])
        
    elif request.is_json and 'texto' in request.json:
        texto = request.json['texto']
        
    braille_resultado = traducir_a_braille(texto)
    gcode_resultado = generar_gcode(braille_resultado)
    
    return jsonify({
        'status': 'ok',
        'braille': braille_resultado,
        'gcode': gcode_resultado
    })
    
if __name__ == '__main__':
    app.run(host='0.0.0.0', port=5000, debug=False)